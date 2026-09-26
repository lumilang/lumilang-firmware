/*
 * The store, on the panel.
 *
 * This is the plugin that closes the loop, and it is worth being precise about
 * which loop, because "install" here does not mean what it means on a phone
 * and a manager that pretended otherwise would be lying about the machine it
 * runs on.
 *
 *   the catalogue   fetched from the store's origin, which ships inside this
 *                   image (cap_store_origin). The image carries the store's
 *                   *location*, never its contents - otherwise announcing a
 *                   new set would require shipping an image to say so, which
 *                   is circular, since the image is the thing being announced.
 *
 *   the choice      a set is a combination somebody composed. Under PLG-1 a
 *                   plugin is linked, not loaded, so what is on offer is not
 *                   an arbitrary basket of plugins - it is the images that
 *                   exist.
 *
 *   the act         following a set writes one URL (cap_store_follow). That is
 *                   the whole of it. The panel's once-a-minute manifest check
 *                   (OTA-3) then finds a newer image on the new channel and
 *                   installs it down the path it already had, with OTA-2's
 *                   probation and OTA-4's rollback, because it *is* that path.
 *                   Nothing in this file downloads, verifies or reboots.
 *
 * So the panel does not restart when you tap a set, and that is correct rather
 * than unfinished: the update happens when the watch task next looks, the same
 * way every other update on this device happens.
 *
 * @req PLG-78 - and since PLG-46..50 and PLG-77, that is no longer the whole
 * subject. A board can hold plugin modules its composed image was never built
 * with: received over the broker into PluginFS, loaded, enumerated, removed -
 * and now asked for. So this screen has a second half, and the reason it is a
 * second half rather than more rows in the first is that "installed" means two
 * genuinely different things on the same board:
 *
 *   in this image              the linker placed it. Nothing at runtime put it
 *                              there and nothing at runtime takes it away; a
 *                              different composed set is what changes it.
 *   on this board's storage    somebody pushed its bytes. They survive a
 *                              reboot, they can be dropped, and they may or
 *                              may not be what the plugin of that id is
 *                              actually running.
 *
 * A row that collapsed those would be telling a person a comfortable thing
 * this device does not know. So each row says which, and offers the one action
 * that is real for it: `remove` for bytes on storage, `ask` for anything else.
 *
 * The ask is the one thing on this screen that does not complete. It publishes
 * a request on this board's own up/plug/request and something has to answer -
 * a person or a tool, since no service in this project watches that topic
 * (requirements/PLG-77.md carries why, and why an HTTPS-direct install was
 * not built instead). Nothing here retries and nothing here invents a
 * progress figure: while bytes stream the row shows the receiver's own
 * written/total, and while nothing is happening it says so in words.
 *
 * Threading. The fetch is submitted rather than run, because an HTTPS round
 * trip on the UI thread is a panel that stops drawing for a second and a half.
 * The runtime owns the worker (PLG-31); the job publishes a catalogue and
 * tick() - which runs on the UI task - takes it and redraws. That split is the
 * reason tick() exists, and it is the same split as before with the task, the
 * volatile phase and the dirty flag taken out of this file.
 *
 * There are two copies of the catalogue on purpose and they are not a lock:
 * s_job is the job's and s_ui is the UI task's, each with exactly one writer,
 * and the only thing that crosses between them is one plug_publish() the
 * runtime copies. Nothing here is volatile, because nothing here is shared.
 */
/* @req PLG-1 */
/* @req PLG-2 */
/* @req OTA-3 */
/* @req PLG-78 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "sdkconfig.h"

#include "cJSON.h"
#include "cap_https.h"
#include "cap_plugins.h"
#include "cap_store.h"
#include "plug.h"

static const char *TAG = "plugins";

/* The catalogue is the largest thing this plugin holds and the reason it has a
 * flash budget worth stating. Bounded rather than grown: cap_https_get refuses
 * a response that does not fit instead of truncating it, because a truncated
 * JSON document parses to nonsense and nobody notices for a week. */
#define CAT_MAX   2048
/* Sized to the worst case test_plugin_manager.c builds - PLUGS_MAX board rows
 * and SETS_MAX sets, every id and title at its longest: 5938 bytes, plus the
 * 256 the set loop keeps in hand. A document that runs out of buffer loses its
 * trailing rows silently. Heap, from plug_doc_alloc(), only while a view is
 * built and rendered. @req CAP-5 */
#define VIEW_MAX  6194
#define SETS_MAX  8

/* How many plugin rows this screen will draw. PluginFS itself holds at most
 * eight entries (PLUGINFS_MAX_ENTRIES, CAP_PLUGINS_MAX), so eight covers
 * everything a board can be holding; what it can cut into is the tail of the
 * linked set's own apps, which is why storage rows are filled first - what the
 * board *has* outranks what it could be asked for. */
#define PLUGS_MAX ((int) CAP_PLUGINS_MAX)

static char *s_view;   /* plug_doc_alloc()'s: the core frees it once rendered */
static char s_state[192];

typedef enum { IDLE, FETCHING, READY, FAILED } phase_t;

/* One row per published set, parsed out of the catalogue so the view builder
 * does not have to re-walk the JSON on every redraw.
 *
 * The channel URL used to be here too, built once by the fetch. It is not, now
 * that the row travels between two threads: it is four times the size of the
 * rest of the row, it is a pure function of the origin and the id, and event()
 * can rebuild it in a snprintf at the moment somebody taps. A snapshot should
 * carry what the screen needs, not what is convenient to have computed. */
typedef struct {
    char id[24];
    char title[32];
} set_row_t;

/* What one fetch produced: everything the screen shows and nothing else. This
 * is what crosses the boundary, and the runtime copies it. */
typedef struct {
    phase_t   phase;
    char      note[96];       /* the sentence under the title */
    int       nsets;
    set_row_t sets[SETS_MAX];
} cat_t;

static cat_t s_job;           /* the job's, written only inside a job */
static cat_t s_ui;            /* the UI task's, written only on the UI task */
static char  s_cat[CAT_MAX];  /* the raw document: job-owned, never shared */

/* ------------------------------------------------------- what this board has
 *
 * Entirely UI-task state, unlike the catalogue above: every field comes from a
 * capability call that returns immediately (cap_plugins.h - the list and the
 * removal are local, and the ask is one publish), so there is no job, no
 * snapshot and nothing to copy between threads. @req PLG-78
 */
typedef enum {
    PM_IN_IMAGE = 0,      /* the linker placed it; no runtime bytes for it */
    PM_PUSHED_RUNNING,    /* bytes on storage, and it is running them (PLG-41) */
    PM_ON_STORAGE,        /* bytes on storage the plugin of that id is not running */
    PM_NOT_COMPOSED,      /* bytes on storage for an id this image has no plugin for */
    PM_ASKED,             /* a request is outstanding; s_asked carries the words */
} pm_state_t;

typedef struct {
    char    id[CAP_PLUGINS_ID_LEN];
    uint8_t state;            /* pm_state_t, one byte because eight of these live */
} plug_row_t;

/* Four of the five states are one fixed phrase, so they are an enum and a
 * lookup rather than eight copies of a string: 8 x 28 bytes of DRAM held for
 * the life of the image, to save a switch that costs nothing (the RAM-over-CPU
 * rule in CLAUDE.md, at its smallest). The fifth changes as bytes arrive, and
 * there is only ever one request, so it gets the one buffer. */
static plug_row_t s_plugs[PLUGS_MAX];
static int        s_nplugs;
static char       s_asked[28];
static bool       s_asked_held;   /* the request's id is also on storage */
/* Which row's remove is one tap from happening, or -1. See needs_confirming()
 * on why only some rows get this. */
static int        s_confirm = -1;
/* What cap_plugins_status() said when the rows were last built, so tick() can
 * tell a push that has moved from a screen that is already right. The phrase
 * and not the byte count: `written` moves with every MQTT fragment and the
 * phrase changes at one percent, so comparing bytes would rebuild the whole
 * document dozens of times to draw the same words. */
static cap_plugins_req_t s_req_state;
/* False until the board has actually been read once. view() runs before the
 * first tick() - plug_open() renders immediately - so without this the first
 * frame of this screen states "nothing has been pushed here" about a board
 * nobody has asked yet, which is the one kind of sentence this file exists not
 * to print. */
static bool       s_read;

static void redraw(void);
static void rebuild(void);

/* --------------------------------------------------------------- the fetch */

static void parse(void)
{
    s_job.nsets = 0;
    cJSON *j = cJSON_Parse(s_cat);
    if (!j) {
        snprintf(s_job.note, sizeof(s_job.note), "the catalogue did not parse");
        s_job.phase = FAILED;
        return;
    }
    cJSON *sets = cJSON_GetObjectItem(j, "sets");
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, sets) {
        if (s_job.nsets >= SETS_MAX) {
            break;
        }
        cJSON *sid = cJSON_GetObjectItem(it, "id");
        cJSON *ttl = cJSON_GetObjectItem(it, "title");
        cJSON *st  = cJSON_GetObjectItem(it, "state");
        cJSON *tgt = cJSON_GetObjectItem(it, "target");
        /* Only what a panel can actually follow. A set the store lists as
         * unpublished has no channel and no image; offering it would be
         * offering a button that cannot work. */
        if (!cJSON_IsString(sid) ||
            !(cJSON_IsString(st) && !strcmp(st->valuestring, "published"))) {
            continue;
        }
        /* And only what this board could run. A set is composed for one chip
         * - the identifier hashes the target, so the C3 and the S3 builds of
         * the same plugins are different sets with different images - and an
         * image for another chip is refused by the bootloader's own header
         * check after it has been downloaded and written. Refusing it here
         * means the set is never offered, rather than offered and then
         * failing as an update nobody watched. A catalogue entry that names
         * no target is let through: that is every catalogue published before
         * this field existed, and refusing those would empty the list. */
        /* The same question panel_ota.c asks through store_target_ok()
         * (panel/main/store_url.h) - answered here rather than by including
         * that header, which test_boundaries.py correctly refuses: a plugin
         * reaches only what its own manifest declares, and this plugin
         * declares no core module. CONFIG_IDF_TARGET only exists under the
         * real toolchain; the host tier has no chip to be wrong for, so a
         * target-labelled entry is never refused there. */
#ifdef ESP_PLATFORM
        if (cJSON_IsString(tgt) && *tgt->valuestring &&
            strcmp(tgt->valuestring, CONFIG_IDF_TARGET) != 0) {
            continue;
        }
#else
        (void) tgt;
#endif
        set_row_t *r = &s_job.sets[s_job.nsets++];
        snprintf(r->id, sizeof(r->id), "%s", sid->valuestring);
        snprintf(r->title, sizeof(r->title), "%s",
                 cJSON_IsString(ttl) ? ttl->valuestring : sid->valuestring);
    }
    cJSON_Delete(j);

    if (!s_job.nsets) {
        snprintf(s_job.note, sizeof(s_job.note),
                 "the store lists no published set");
    } else {
        char mine[24];
        if (cap_store_set(mine, sizeof(mine))) {
            snprintf(s_job.note, sizeof(s_job.note), "%d sets - on %.10s",
                     s_job.nsets, mine);
        } else {
            snprintf(s_job.note, sizeof(s_job.note),
                     "%d sets - this image is uncomposed", s_job.nsets);
        }
    }
    s_job.phase = READY;
}

/* One sentence per thing that can go wrong, and they are different sentences
 * because they have different answers.
 *
 * The order below is the order of the questions a person would ask: is there
 * a network, does the name work, does the connection work, does the security
 * work. Nothing here says "unreachable", because that word describes the
 * panel's ignorance rather than the store's state.
 *
 * Kept to what fits: the note is 96 bytes, the label under the title is xs on
 * a 320 px panel and wraps to three lines, and a sentence that runs past that
 * is a sentence nobody finishes reading. */
static const char *trouble(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_INVALID_STATE:  return "no network yet";
    case ESP_ERR_NOT_FOUND:      return "the store's name does not resolve";
    case CAP_HTTPS_ERR_NO_CONNECTION:
                                 return "cannot reach the store";
    case ESP_ERR_TIMEOUT:        return "the store ran out of time";
    case ESP_ERR_NO_MEM:         return "not enough memory to talk to the store";
    case ESP_ERR_NOT_ALLOWED:    return "the store's certificate was refused";
    case ESP_ERR_INVALID_SIZE:   return "catalogue too large";
    default:                     return "the store did not answer";
    }
}

/* @glass-hazard OTA-3: a failed refetch here used to never clear s_job.nsets/sets, so tick() copied stale, still-tappable rows onto a new failure note - found 2026-09-02, confirmed on the real board's up/log on 2026-09-10 and fixed the same day (PLG-20, #457); kept because host/QEMU tests missed it and only glass caught it. See REG-6. */
static void fetch_job(void *arg)
{
    (void) arg;
    char url[256];
    /* device.json, not catalogue.json. The latter is written for a person -
     * provenance, withdrawal reasons, a summary per plugin - and runs to an
     * order of magnitude more than this buffer holds. The store publishes both
     * from one structure in one pass; this is the one addressed to a panel. */
    snprintf(url, sizeof(url), "%sdevice.json", cap_store_origin());

    size_t got = 0;
    esp_err_t err = cap_https_get(url, s_cat, sizeof(s_cat), &got);
    if (err != ESP_OK) {
        /* Named, not swallowed - and the naming goes further than it used to.
         * "the store is unreachable" and "the store sent something too big"
         * were already different problems for whoever is standing at the
         * panel, and only one of them was fixed by waiting. But "unreachable"
         * was still four problems wearing one coat: no address yet, a name
         * that does not resolve, a TCP connection that never completed, and a
         * TLS handshake that ran out of time, out of heap or out of trust.
         * They have different fixes - wait, check DNS, check the network,
         * check the clock and the certificate - and a panel that says the same
         * six words for all of them has told nobody anything.
         *
         * The sentence is built here and the measurements come from the
         * capability, because only this plugin knows the host at the other end
         * is "the store" and only the capability knows what the handshake had
         * to work with. */
        const char *why = cap_https_why();
        snprintf(s_job.note, sizeof(s_job.note), "%s%s%.52s",
                 trouble(err), why[0] ? " - " : "", why);
        ESP_LOGW(TAG, "%s [%s] (%s)", s_job.note, esp_err_to_name(err), url);
        /* A failed fetch is not "the old list, plus a warning": without this,
         * FAILED publishes alongside whatever nsets/sets[] the last good
         * parse() left, and event()'s follow.N bounds check would still
         * accept a tap on a row nobody just offered. Found on a booted panel,
         * tappable and committing cap_store_follow() to a rejected catalogue
         * (~/research/verify-store-remote.md #1.4). @req PLG-20 */
        s_job.nsets = 0;
        s_job.phase = FAILED;
    } else {
        s_cat[got < CAT_MAX ? got : CAT_MAX - 1] = '\0';
        parse();
    }
    /* One publish, at the end. If the app left the screen while the store was
     * answering, the runtime drops this and the panel never flickers a
     * catalogue onto whatever is showing instead. */
    plug_publish(&s_job, sizeof(s_job));
}

static void start_fetch(void)
{
    if (plug_working()) {
        return;                       /* already asking */
    }
    s_ui.phase = FETCHING;
    snprintf(s_ui.note, sizeof(s_ui.note), "asking the store...");
    redraw();
    if (!plug_submit(fetch_job, NULL)) {
        /* The runtime had no room to start its worker. On a panel this is a
         * device with no memory for another task, and it is worth saying out
         * loud rather than waiting forever for a fetch that never began. */
        snprintf(s_ui.note, sizeof(s_ui.note), "could not start the fetch");
        s_ui.phase = FAILED;
        redraw();
    }
}

/* ------------------------------------------------- what this board has, read */

static void add_row(const char *id, pm_state_t state)
{
    if (s_nplugs >= PLUGS_MAX) {
        return;
    }
    plug_row_t *r = &s_plugs[s_nplugs++];
    snprintf(r->id, sizeof(r->id), "%s", id);
    r->state = (uint8_t) state;
}

/* Whether this board holds bytes it could drop for this row. The three
 * storage states are; the request row is too when its id is also on storage
 * (an update asked for), except while that push is arriving - PluginFS refuses
 * a removal while it has a writer open. */
static bool removable(const plug_row_t *r)
{
    if (r->state == PM_ASKED) {
        return s_asked_held && s_req_state != CAP_PLUGINS_ARRIVING;
    }
    return r->state == PM_PUSHED_RUNNING || r->state == PM_ON_STORAGE
           || r->state == PM_NOT_COMPOSED;
}

/* What a row says about itself, under its own name. One phrase per real case,
 * and they are five different sentences because they are five different facts
 * about the same board - the same reason trouble() above writes a sentence per
 * failure instead of printing a code. */
static const char *state_text(const plug_row_t *r)
{
    switch ((pm_state_t) r->state) {
    case PM_PUSHED_RUNNING: return "pushed, running";
    case PM_ON_STORAGE:     return "on storage, not running";
    case PM_NOT_COMPOSED:   return "pushed, not composed";
    case PM_ASKED:          return s_asked;
    default:                return "in this image";
    }
}

static int row_of(const char *id)
{
    for (int i = 0; i < s_nplugs; i++) {
        if (!strcmp(s_plugs[i].id, id)) {
            return i;
        }
    }
    return -1;
}

/* Write the outstanding request's phrase into s_asked, or return false when
 * there is nothing to say. `arriving` is the only state with a number in it,
 * and that number is the receiver's own written/total (cap_plugins.h): no
 * rate, no estimate, and nothing at all while a request is merely waiting,
 * because there is nothing measured to show. */
static bool asked_phrase(const cap_plugins_status_t *st)
{
    switch (st->state) {
    case CAP_PLUGINS_WAITING:
        snprintf(s_asked, sizeof(s_asked), "asked - waiting");
        return true;
    case CAP_PLUGINS_ARRIVING:
        if (st->total > 0) {
            snprintf(s_asked, sizeof(s_asked), "arriving %u%%",
                     (unsigned) ((uint64_t) st->written * 100u / st->total));
        } else {
            snprintf(s_asked, sizeof(s_asked), "arriving");
        }
        return true;
    case CAP_PLUGINS_UNANSWERED:
        snprintf(s_asked, sizeof(s_asked), "asked - nobody answered");
        return true;
    default:
        return false;       /* NONE, and INSTALLED, which storage already says */
    }
}

/* Rebuild the plugin half of the screen from what the board says right now.
 *
 * The outstanding request first, then storage, then this image's own apps.
 * That order is the bound, and it is the order of how much would be lost by
 * dropping a row: PLUGS_MAX is PluginFS's own ceiling, so a board holding the
 * full eight plus a request outstanding is one row over - and the row that
 * must not be the one to vanish is the one a person is standing there waiting
 * for. What gets cut instead is the tail of a large composed set's list of
 * things that could be asked for, which is still on offer a moment later. */
static void refresh_plugs(void)
{
    s_nplugs = 0;
    s_confirm = -1;
    s_req_state = CAP_PLUGINS_NONE;
    s_asked_held = false;
    s_read = true;
    if (!cap_plugins_available()) {
        return;
    }

    cap_plugins_status_t st;
    cap_plugins_status(&st);
    s_req_state = st.state;
    if (asked_phrase(&st)) {
        add_row(st.id, PM_ASKED);
    }

    cap_plugins_entry_t held[CAP_PLUGINS_MAX];
    size_t n = cap_plugins_installed(held, CAP_PLUGINS_MAX);
    if (n > CAP_PLUGINS_MAX) {
        /* The capability's contract: the count is the board's, the array is
         * the caller's, and the first may exceed the second (snprintf's own
         * shape). Reading past `held` is what this stops. */
        n = CAP_PLUGINS_MAX;
    }
    for (size_t i = 0; i < n; i++) {
        if (row_of(held[i].id) >= 0) {
            s_asked_held = true;    /* already carried above, as the request */
            continue;
        }
        const plug_entry_t *p = plug_find(held[i].id);
        pm_state_t state;
        if (p == NULL) {
            /* Bytes for an id this image has no plugin for at all - PLG-49's
             * whole point, and the case PLUGLIST had to be extended to see. */
            state = PM_NOT_COMPOSED;
        } else if (!strcmp(plug_origin(p), "pushed")) {
            state = PM_PUSHED_RUNNING;
        } else {
            /* On storage, and the plugin of that id is running the bytes the
             * linker placed instead - a push that landed for a plugin with no
             * reload(), or one that arrived before the last reboot. Not a
             * fault, and not the same thing as either neighbour. */
            state = PM_ON_STORAGE;
        }
        add_row(held[i].id, state);
    }

    /* And what this image links but has no runtime bytes for. The table
     * directly, the way launcher.c walks it - plug_first_app()/plug_next_app()
     * are navigation, not enumeration: they set the active app, so reading the
     * set with them would change which screen the panel is on. */
    for (size_t i = 0; i < g_plug_count && s_nplugs < PLUGS_MAX; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        if (p->kind != PLUG_APP || row_of(p->id) >= 0) {
            continue;       /* a library is not something a person picks off a list */
        }
        add_row(p->id, PM_IN_IMAGE);
    }
}

/* ---------------------------------------------------------------- the view */

/* The board's own half of the document, appended at `n`; returns where it
 * left off. Its own function because build() crossed complexcheck.py's
 * 100-line gate with it inlined, and because the two halves answer
 * different questions - what images exist, and what this board holds.
 * @req PLG-78 */
/* Appends at `n`; a truncated append leaves `n` at the last byte, so the next
 * one is given room 1 and not a negative size (an out-of-bounds write). */
static int view_add(int n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(s_view + n, (size_t) (VIEW_MAX - n), fmt, ap);
    va_end(ap);
    return (w < 0 || n + w >= VIEW_MAX) ? VIEW_MAX - 1 : n + w;
}

static int build_plugs(int n)
{
    /* --------------------------------------------- what this board has
     *
     * Drawn only when there is a capability behind it. An image whose panel
     * carries no plugin receiver cannot list, ask or remove anything, and the
     * honest screen for that is the one this plugin has always had - not this
     * one with every control refusing. @req PLG-78 */
    if (cap_plugins_available()) {
        n = view_add(n,
                      "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"on this board\","
                      "\"class\":\"head\"},");
        /* `s_read`, not just `!s_nplugs`: view() runs on plug_open(), which is
         * before this screen's first tick(), so on the very first frame the
         * list is empty because nobody has looked yet rather than because the
         * board is. Saying so would be the exact shape of comfortable-but-
         * false sentence this file's header is about. */
        if (!s_nplugs && s_read) {
            n = view_add(n,
                          "{\"type\":\"label\",\"width\":\"fill\",\"max_lines\":2,"
                          "\"text_overflow\":\"wrap\","
                          "\"text\":\"this image composes no app, and nothing "
                          "has been pushed here\",\"class\":\"sub\"},");
        }
        for (int i = 0; i < s_nplugs && n < VIEW_MAX - 320; i++) {
            const plug_row_t *r = &s_plugs[i];
            /* One row, one target. The name and its state are a label - a
             * label is not a target (TOUCH.md rule 1) - and the button beside
             * them is the whole of what can be tapped, at 72x46 on a board
             * whose 7 mm floor is 46 px. `remove` is destructive, so it is
             * coloured as such and asks first when the row is one this device
             * is currently relying on. */
            bool drop = removable(r);
            const char *verb   = drop ? "rm" : "ask";
            const char *label  = drop ? "remove" : "ask";
            const char *style  = drop ? "danger" : "act";
            if (i == s_confirm) {
                label = "really?";
            }
            n = view_add(n,
                          /* 58, not 46: the `row` style carries pad 6, so a
                           * 46 px control inside a 46 px row is clipped to 34
                           * by its own parent - uicheck.py's TOUCH-16, and the
                           * same mistake the header row above made. The row is
                           * sized from what it carries plus what the style
                           * inserts. */
                          "{\"type\":\"row\",\"width\":\"fill\",\"height\":58,"
                          "\"align\":\"center\",\"gap\":6,\"class\":\"row\","
                          "\"children\":["
                          "{\"type\":\"col\",\"width\":\"fill\",\"children\":["
                          "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"%s\",\"class\":\"name\"},"
                          "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"%s\",\"class\":\"sub\"}]},"
                          /* Both the widget name and the verb are keyed by the
                           * plugin, never by the row index - the same shape
                           * the set buttons below use. The index moves
                           * whenever the board's contents do, and tick()
                           * rebuilds this list when a push completes with no
                           * tap involved: a verb carrying `2` can be
                           * dispatched against a list where row 2 is no longer
                           * the plugin whose button was drawn and pressed. On
                           * `remove` that is the wrong plugin deleted. An id
                           * cannot drift out from under the widget carrying
                           * it. */
                          "{\"type\":\"button\",\"id\":\"pm_%s_%s\",\"width\":72,\"height\":46,"
                          "\"class\":\"%s\",\"text\":\"%s\","
                          "\"on\":{\"tap\":{\"emit\":\"%s.%s\"}}}]},",
                          r->id, state_text(r), verb, r->id, style, label, verb, r->id);
        }
        n = view_add(n,
                      "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"sets\","
                      "\"class\":\"head\"},");
    }

    return n;
}

static void build(void)
{
    s_view = plug_doc_alloc(VIEW_MAX);
    if (!s_view) {
        return;
    }
    int n = 0;
    n = view_add(n,
                  "{\"lumilang\":1,\"id\":\"plugin-manager\","
                  "\"classes\":{"
                  "\"title\":{\"font\":\"body\",\"color\":\"fg\"},"
                  "\"note\":{\"font\":\"caption\",\"color\":\"muted\"},"
                  "\"row\":{\"background_color\":\"surface_1\",\"border_radius\":6,\"padding\":6},"
                  "\"name\":{\"font\":\"label\",\"color\":\"fg\"},"
                  /* Not bare `accent`: it is a mark, not a text token
                   * (lumilang/SPEC.md, "Colour: a token is a name"), and reads at
                   * APCA Lc 65.4 on this page, under a caption's 75. */
                  "\"act\":{\"font\":\"caption\",\"color\":\"on_accent_container\","
                  "\"background_color\":\"accent_container\",\"border_radius\":6},"
                  /* A section heading, so the two halves of this screen are
                   * told apart by structure and not only by wording. */
                  "\"head\":{\"font\":\"caption\",\"color\":\"muted\"},"
                  /* What a row says about itself, under its own name. */
                  "\"sub\":{\"font\":\"caption\",\"color\":\"muted\"},"
                  /* Destructive, and deliberately not coloured `danger`: that
                   * token is a mark, not a text colour, and a caption painted
                   * in it is the same unreadable-at-night mistake as `accent`
                   * above. What separates this control from its neighbour is
                   * the word on it, a surface that is not the accent family's,
                   * and the confirmation step - which is the part that
                   * actually prevents the mistake. */
                  "\"danger\":{\"font\":\"caption\",\"color\":\"fg\","
                  "\"background_color\":\"surface_3\",\"border_radius\":6}},"
                  /* Scrolls: sets plus plugins overflow a 320x240 panel, and
                   * lumilang/SPEC.md scrolls nothing that does not say so - an
                   * unscrolled row past the edge is drawn but untappable. */
                  "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
                  "\"scroll\":\"y\","
                  "\"padding\":6,\"gap\":5,\"children\":[");

    n = view_add(n,
                  /* The header row carries a height and its buttons carry a
                   * size. Without them both came out zero-high - a control
                   * that draws its label and cannot be hit, which is the
                   * failure lumilang/TOUCH.md rule 1 is about. `text` on the
                   * button rather than a child label so the caption centres. */
                  /* Taller than the 46 px button it carries, or the row clips
                   * the target (TOUCH-16). */
                  "{\"type\":\"row\",\"width\":\"fill\",\"height\":52,\"align\":\"center\","
                  "\"gap\":6,\"children\":["
                  "{\"type\":\"label\",\"id\":\"pm_title\",\"text\":\"Plugins\",\"class\":\"title\"},"
                  "{\"type\":\"spacer\"},"
                  /* 46 px: lumilang/TOUCH.md rule 1's 7 mm floor on both boards. */
                  "{\"type\":\"button\",\"id\":\"pm_reload\",\"width\":64,\"height\":46,"
                  "\"class\":\"act\",\"text\":\"reload\","
                  "\"on\":{\"tap\":{\"emit\":\"reload\"}}}]},");

    /* The note is bound rather than baked in, so a state-only refresh can
     * change "asking the store..." to a result without rebuilding the list.
     *
     * Filled and wrapped, which it was not. A hug-width label is as wide as
     * its text and never overflows - it just runs off the panel - and that was
     * survivable while every note was three words. A note that names which of
     * five failures happened is a sentence, and a sentence that leaves the
     * screen on the right is worse than the four words it replaced. Three
     * lines of xs is 96 bytes with room to spare. */
    n = view_add(n,
                  "{\"type\":\"label\",\"id\":\"pm_note\",\"width\":\"fill\","
                  "\"max_lines\":3,\"text_overflow\":\"wrap\","
                  "\"text\":{\"$\":\"note\"},\"class\":\"note\"},");

    n = build_plugs(n);

    for (int i = 0; i < s_ui.nsets && n < VIEW_MAX - 256; i++) {
        n = view_add(n,
                      "{\"type\":\"button\",\"id\":\"set_%s\",\"width\":\"fill\","
                      "\"height\":46,\"class\":\"row\",\"text\":\"%s\","
                      "\"on\":{\"tap\":{\"emit\":\"follow.%d\"}}},",
                      s_ui.sets[i].id, s_ui.sets[i].title, i);
    }

    if (n > 0 && s_view[n - 1] == ',') {
        n--;
    }
    view_add(n, "]}}");
}

static void redraw(void)
{
    /* The note is the only thing that changes between most redraws, so it
     * travels as state, patched against the document already up. The list
     * changes only through plug_open(), which asks view() again. */
    snprintf(s_state, sizeof(s_state), "{\"note\":\"%s\"}", s_ui.note);
    plug_patch(s_state);
}

static const char *view(void)
{
    build();
    return s_view;
}

/* --------------------------------------------------------------- lifecycle */

static esp_err_t init(void)
{
    s_ui.phase = IDLE;
    snprintf(s_ui.note, sizeof(s_ui.note), "tap reload to ask the store");
    return ESP_OK;
}

/* Redraw when, and only when, something a person could see has changed.
 *
 * The two early-outs are the whole point, because everything past them takes
 * the receiver's lock - the same lock the MQTT task holds across a PluginFS
 * flash write - and this runs on every UI pass:
 *
 *   nothing outstanding   WAITING and ARRIVING are the only states that move
 *                         on their own. NONE means nobody asked; INSTALLED and
 *                         UNANSWERED are where a request stops until the next
 *                         ask replaces it. A screen sitting in any of the
 *                         three has nothing to watch for, which is the state
 *                         this screen is in for nearly all of its life.
 *   the words are the same  the comparison is the rendered phrase, not the
 *                         byte count behind it: `written` moves with every
 *                         MQTT fragment and the phrase changes at one percent,
 *                         so comparing bytes would rebuild the whole document
 *                         - and print an @@OPEN line - dozens of times to draw
 *                         the identical row.
 * @req PLG-78 */
static void follow_the_push(void)
{
    if (s_req_state != CAP_PLUGINS_WAITING && s_req_state != CAP_PLUGINS_ARRIVING) {
        return;
    }
    cap_plugins_status_t st;
    cap_plugins_status(&st);
    char before[sizeof(s_asked)];
    snprintf(before, sizeof(before), "%s", s_asked);
    if (st.state == s_req_state && asked_phrase(&st)
        && !strcmp(before, s_asked)) {
        return;
    }
    /* An arriving push that just finished changes the list, not only the
     * phrase - the id moves from "asked" to something on storage - so this
     * rebuilds rather than restating, the same reason tick() below calls
     * plug_open() rather than redraw() alone on a fresh catalogue. */
    rebuild();
}

/* Opened: ask the store, so the panel shows what is on offer without anyone
 * having to know there is a reload button. */
/* @glass-hazard OTA-3: still an unconditional copy of fetch_job()'s snapshot, but no longer a stale one on a FAILED refetch now that fetch_job()'s nsets=0 fix (PLG-20, #457) runs first - same incident as fetch_job()'s marker, the other half of the same bug. See REG-6. */
static void tick(void)
{
    if (s_ui.phase == IDLE) {
        /* Opening asks the board as well as the store, and asks it here
         * rather than in init(): init() runs inside plug_start_all(), which
         * can be before the application has registered the capability, and a
         * screen built from "not available yet" would stay that way until
         * somebody tapped reload. */
        refresh_plugs();
        plug_open("plugin-manager");    /* not rebuild(): start_fetch() redraws */
        start_fetch();
        return;
    }
    follow_the_push();
    size_t n = 0;
    const cat_t *got = plug_take(&n);
    if (got && n == sizeof(*got)) {
        s_ui = *got;
        /* Rebuilt on every fresh catalogue, not only a READY one - the other
         * half of fetch_job()'s nsets=0 fix (see its comment): build() is
         * the only thing that removes a row's button, so restating state
         * onto the old structure (redraw() alone) would leave a FAILED
         * result's now-empty nsets still showing the old rows. @req PLG-20 */
        plug_open("plugin-manager");
        redraw();
    }
}

/* Does removing this row need asking first?
 *
 * Only where the answer could surprise somebody: the app currently on screen
 * behind this one, and a plugin whose pushed bytes are what it is running
 * right now (PLG-41's override - dropping those puts it back on the bytes the
 * linker placed, which is a change a person should have meant). Everything
 * else removes on the tap, because a confirmation on every action is a
 * confirmation nobody reads and the two that matter would be lost in it.
 * @req PLG-78 */
static bool needs_confirming(const plug_row_t *r)
{
    const plug_entry_t *p = plug_find(r->id);
    if (p == NULL) {
        return false;                        /* nothing in this image runs it */
    }
    return p == plug_active() || !strcmp(plug_origin(p), "pushed");
}

/* Re-read the board, rebuild the document, and put the note back on it. The
 * three go together everywhere the plugin half changes, and they are one call
 * because they had begun to drift apart - one site was already omitting the
 * redraw and another the reopen. */
static void rebuild(void)
{
    refresh_plugs();
    plug_open("plugin-manager");
    redraw();
}

/* `ask.<id>` and `rm.<id>`: the two things this screen can do to the board
 * itself. The verb carries the plugin id and not a row number - see the button
 * in build_plugs() for why that matters on a destructive action.
 *
 * Both answer in the note, in the same voice trouble() uses for the store -
 * the capability hands back a sentence rather than a code, because the
 * sentence is the product and the panel is where it is read. */
static void plug_act(bool removing, const char *id)
{
    int i = row_of(id);
    if (i < 0) {
        return;         /* the list moved out from under the tap; next redraw is right */
    }
    plug_row_t *r = &s_plugs[i];
    char why[112] = {0};

    if (removing && s_confirm != i && needs_confirming(r)) {
        s_confirm = i;
        snprintf(s_ui.note, sizeof(s_ui.note),
                 "%.14s is running right now - tap again to remove it",
                 r->id);
        plug_open("plugin-manager");         /* the button reads "really?" now */
        redraw();
        return;
    }

    esp_err_t err = removing ? cap_plugins_remove(r->id, why, sizeof(why))
                             : cap_plugins_request(r->id, why, sizeof(why));
    if (err != ESP_OK) {
        /* 80, not 96: the prefix has to be paid for out of the note, the same
         * arithmetic the follow refusal below already does. */
        snprintf(s_ui.note, sizeof(s_ui.note), "refused: %.80s",
                 why[0] ? why : esp_err_to_name(err));
    } else if (removing) {
        snprintf(s_ui.note, sizeof(s_ui.note), "removed %.14s", r->id);
    } else {
        /* Deliberately not "installing", for the same reason following a set
         * is not: nothing is arriving yet. Somebody has to see this request
         * and answer it, and saying so is the difference between a screen a
         * person can act on and one they wait at. */
        snprintf(s_ui.note, sizeof(s_ui.note),
                 "asked for %.14s - waiting for somebody to push it", r->id);
    }
    rebuild();
}

static void event(const char *verb)
{
    if (!verb) {
        return;
    }
    /* Any tap that is not the confirmation itself takes the confirmation back.
     * Handled here rather than in each branch so a verb added later cannot
     * leave a primed "really?" sitting on the screen. */
    if (s_confirm >= 0 && strncmp(verb, "rm.", 3)) {
        s_confirm = -1;
    }
    if (!strcmp(verb, "home")) {
        plug_home();
        return;
    }
    if (!strncmp(verb, "ask.", 4)) {
        plug_act(false, verb + 4);
        return;
    }
    if (!strncmp(verb, "rm.", 3)) {
        plug_act(true, verb + 3);
        return;
    }
    if (!strcmp(verb, "reload")) {
        /* A reload re-reads the board as well as the store. They are two
         * different questions and the button says neither of them on purpose:
         * "what is going on" is one thing a person wants, and splitting it
         * into two buttons would be the screen's structure leaking out. */
        refresh_plugs();
        s_ui.phase = IDLE;
        /* Same hazard as fetch_job()/tick() above, reached a different way:
         * the round trip a reload starts is exactly the window a stale row
         * could still be tapped in, so it has to be cleared here too rather
         * than only once a fetch lands. @req PLG-20 */
        s_ui.nsets = 0;
        plug_open("plugin-manager");
        redraw();
        return;
    }
    if (!strncmp(verb, "follow.", 7)) {
        int i = atoi(verb + 7);
        if (i < 0 || i >= s_ui.nsets) {
            return;
        }
        /* The channel URL, rebuilt here rather than carried in the snapshot.
         * cap_store_follow writes it and nothing more - no socket, no round
         * trip - so it stays on the UI task where the tap arrived. */
        char url[192];
        snprintf(url, sizeof(url), "%ssets/%s/firmware.json",
                 cap_store_origin(), s_ui.sets[i].id);
        char why[96] = {0};
        esp_err_t err = cap_store_follow(url, why, sizeof(why));
        if (err == ESP_OK) {
            /* Deliberately not "installing". Nothing is being installed yet:
             * the panel is now following a different channel and the update
             * happens when the watch task next looks. Saying "installing"
             * would describe a progress bar that does not exist. */
            snprintf(s_ui.note, sizeof(s_ui.note),
                     "following %.10s",
                     s_ui.sets[i].id);
        } else {
            /* `why` is as long as this buffer on its own, so the prefix has
             * to be paid for out of it rather than added to it. */
            snprintf(s_ui.note, sizeof(s_ui.note), "refused: %.80s",
                     why[0] ? why : esp_err_to_name(err));
        }
        redraw();
        return;
    }
}

static void stop(void)
{
    /* Nothing to undo. A fetch in flight is left to finish - killing a job
     * mid-TLS is how a socket gets leaked - and the runtime drops whatever it
     * publishes, so there is no dirty flag left here to clear and no way for a
     * catalogue to land on an app that has taken the screen. */
}

const plug_api_t plugin_manager_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
