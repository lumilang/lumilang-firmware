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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "sdkconfig.h"

#include "cJSON.h"
#include "cap_https.h"
#include "cap_store.h"
#include "plug.h"

static const char *TAG = "plugins";

/* The catalogue is the largest thing this plugin holds and the reason it has a
 * flash budget worth stating. Bounded rather than grown: cap_https_get refuses
 * a response that does not fit instead of truncating it, because a truncated
 * JSON document parses to nonsense and nobody notices for a week. */
#define CAT_MAX   2048
#define VIEW_MAX  3072
#define SETS_MAX  8

static char s_view[VIEW_MAX];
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

static void redraw(void);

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

/* ---------------------------------------------------------------- the view */

static void build(void)
{
    int n = 0;
    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"lumilang\":1,\"id\":\"plugin-manager\","
                  "\"styles\":{"
                  "\"title\":{\"font\":\"md\",\"color\":\"fg\"},"
                  "\"note\":{\"font\":\"xs\",\"color\":\"muted\"},"
                  "\"row\":{\"bg\":\"surface\",\"radius\":6,\"pad\":6},"
                  "\"name\":{\"font\":\"sm\",\"color\":\"fg\"},"
                  "\"act\":{\"font\":\"xs\",\"color\":\"accent\"}},"
                  "\"root\":{\"t\":\"col\",\"w\":\"fill\",\"h\":\"fill\","
                  "\"pad\":6,\"gap\":5,\"children\":[");

    n += snprintf(s_view + n, VIEW_MAX - n,
                  /* The header row carries a height and its buttons carry a
                   * size. Without them both came out zero-high - a control
                   * that draws its label and cannot be hit, which is the
                   * failure lumilang/TOUCH.md rule 1 is about. `text` on the
                   * button rather than a child label so the caption centres. */
                  "{\"t\":\"row\",\"w\":\"fill\",\"h\":40,\"align\":\"center\","
                  "\"gap\":6,\"children\":["
                  "{\"t\":\"label\",\"id\":\"pm_title\",\"text\":\"Plugins\",\"s\":\"title\"},"
                  "{\"t\":\"spacer\"},"
                  "{\"t\":\"button\",\"id\":\"pm_reload\",\"w\":56,\"h\":36,"
                  "\"s\":\"act\",\"text\":\"reload\","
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
    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"t\":\"label\",\"id\":\"pm_note\",\"w\":\"fill\","
                  "\"lines\":3,\"overflow\":\"wrap\","
                  "\"text\":{\"$\":\"note\"},\"s\":\"note\"},");

    for (int i = 0; i < s_ui.nsets && n < VIEW_MAX - 256; i++) {
        n += snprintf(s_view + n, VIEW_MAX - n,
                      "{\"t\":\"button\",\"id\":\"set_%s\",\"w\":\"fill\","
                      "\"h\":46,\"s\":\"row\",\"text\":\"%s\","
                      "\"on\":{\"tap\":{\"emit\":\"follow.%d\"}}},",
                      s_ui.sets[i].id, s_ui.sets[i].title, i);
    }

    if (n > 0 && s_view[n - 1] == ',') {
        n--;
    }
    snprintf(s_view + n, VIEW_MAX - n, "]}}");
}

static void redraw(void)
{
    /* The note is the only thing that changes between most redraws, so it
     * travels as state. The list changes only when a fetch lands, and build()
     * runs then because view() is asked for again. */
    snprintf(s_state, sizeof(s_state), "{\"note\":\"%s\"}", s_ui.note);
    plug_refresh(s_state);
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

/* Opened: ask the store, so the panel shows what is on offer without anyone
 * having to know there is a reload button. */
/* @glass-hazard OTA-3: still an unconditional copy of fetch_job()'s snapshot, but no longer a stale one on a FAILED refetch now that fetch_job()'s nsets=0 fix (PLG-20, #457) runs first - same incident as fetch_job()'s marker, the other half of the same bug. See REG-6. */
static void tick(void)
{
    if (s_ui.phase == IDLE) {
        start_fetch();
        return;
    }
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

static void event(const char *verb)
{
    if (!verb) {
        return;
    }
    if (!strcmp(verb, "home")) {
        plug_home();
        return;
    }
    if (!strcmp(verb, "reload")) {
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
