/*
 * The store, on the panel: sets to follow (following writes one URL; the image arrives down the OTA path),
 * what this board holds beside its image (PLG-78), and the store's Python apps (PLG-79, PLG-107).
 * "Installed" is two facts: linked into this image, or bytes on this board's storage that survive a reboot.
 * Fetches run on the runtime's worker; tick() on the UI task takes the published result. The job's
 * catalogue and s_ui each have one writer, so nothing here is shared or volatile.
 */
/* @req PLG-1 */
/* @req PLG-2 */
/* @req OTA-3 */
/* @req PLG-78 */
/* @req PLG-107 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "sdkconfig.h"

#include "cap_https.h"
#include "cap_plugins.h"
#include "cap_store.h"
#include "json_pick.h"
#include "json_stream.h"
#include "plug.h"

static const char *TAG = "plugins";

/* device.json, read whole: cap_https_get refuses a response over this rather than truncating it. */
#define CAT_MAX   2048
#define SETS_MAX  8

/* A phone sets this: it follows no firmware set, so device.json is not asked for. @req APP-16 */
#ifndef STORE_APPS_ONLY
#define STORE_APPS_ONLY 0
#endif

/* Store apps this screen lists: PluginFS holds no more entries than this, so a board can install no more. */
#define APPS_MAX  ((int) CAP_PLUGINS_MAX)

/* How many plugin rows this screen will draw. PluginFS itself holds at most
 * eight entries (PLUGINFS_MAX_ENTRIES, CAP_PLUGINS_MAX), so eight covers
 * everything a board can be holding; what it can cut into is the tail of the
 * linked set's own apps, which is why storage rows are filled first - what the
 * board *has* outranks what it could be asked for. */
#define PLUGS_MAX ((int) CAP_PLUGINS_MAX)

static plug_doc_writer_t *s_w;   /* the view being written into the parser; no text is held (CAP-6) */

typedef enum { IDLE, FETCHING, READY, FAILED } phase_t;

/* One row per published set, parsed out of the catalogue so the view builder
 * does not have to re-walk the JSON on every redraw.
 *
 * The channel URL used to be here too, built once by the fetch. It is not, now
 * that the row travels between two threads: it is four times the size of the
 * rest of the row, it is a pure function of the origin and the id, and event()
 * can rebuild it in a snprintf at the moment somebody taps. A snapshot should
 * carry what the screen needs, not what is convenient to have computed. */
#define SET_ID_ROOM 24
typedef struct {
    char id[SET_ID_ROOM + 32];   /* the title follows the id's NUL, so it has the room a short id leaves */
} set_row_t;

/* One store app the screen lists. */
typedef struct {
    char     id[CAP_PLUGINS_ID_LEN];
    char     version[CAP_PLUGINS_VERSION_LEN];
    uint32_t bytes;
} app_row_t;

/* What one fetch produced: everything the screen shows and nothing else. This
 * is what crosses the boundary, and the runtime copies it. */
typedef struct {
    phase_t   phase;
    char      note[96];       /* the sentence under the title */
    int       nsets;
    set_row_t sets[SETS_MAX];
    char      apps_note[64];  /* why the store's apps are not listed, or "" */
    int       app_count;
    app_row_t apps[APPS_MAX];
    uint8_t   network_apps;   /* bit n: apps[n] asks for the network */
} cat_t;
_Static_assert(APPS_MAX <= 8, "network_apps holds a bit per row");

/* The file an apps.json entry names: its own url, bytes and sha256, or its bundle's. */
typedef struct {
    char     url[192];
    char     sha256[65];
    bool     broken;          /* a member of the wrong type or too long for its field */
    uint32_t bytes;
} store_file_t;

/* An apps.json entry as the installer takes it; only the fetch and install jobs hold one. */
typedef struct {
    char         id[CAP_PLUGINS_ID_LEN];
    char         kind[12];
    char         version[CAP_PLUGINS_VERSION_LEN];
    char         caps[48];
    bool         network;     /* requires python-net: a network-granted app, PLG-124 */
    store_file_t file;
} app_t;

/* What an install job hands back: one sentence. */
typedef struct {
    char note[96];
} install_result_t;
_Static_assert(sizeof(install_result_t) != sizeof(cat_t), "tick() tells the two results apart by size");

static cat_t s_ui;            /* the UI task's, written only on the UI task */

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
/* The store app being installed, "" when none; the install job reads it, so it outlives the tap. */
static char       s_installing[CAP_PLUGINS_ID_LEN];
/* The progress step the screen last drew, so tick() redraws on a change and not on every byte. */
static unsigned   s_install_step;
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

/* A store string that is safe in a verb, a widget id and a JSON document: [A-Za-z0-9._+-], below `room`. */
static bool plain_text(const char *text, size_t room)
{
    static const char ALLOWED[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-";
    size_t length = strlen(text);
    return length > 0 && length < room && strspn(text, ALLOWED) == length;
}

/* device.json's members this reads; a member named twice is its first (PLG-133). */
static const char *const CATALOGUE_PATHS[] = {"/sets", "/sets/^", "/sets/^/id", "/sets/^/title", "/sets/^/state", "/sets/^/target"};
enum { CATALOGUE_SETS, CATALOGUE_SET, SET_ID, SET_TITLE, SET_STATE, SET_TARGET, CATALOGUE_PATH_COUNT };

/* The id goes into a widget id and the channel's URL. @req SEC-30 */
static void add_set(cat_t *job, const char *set_id, const char *title)
{
    if (!plain_text(set_id, SET_ID_ROOM)) {
        ESP_LOGW(TAG, "left out a set whose id is not a plain name");
        return;
    }
    set_row_t *row = &job->sets[job->nsets++];
    int used = snprintf(row->id, sizeof(row->id), "%s", set_id) + 1;
    size_t room = sizeof(row->id) - (size_t) used;
    if (strlcpy(row->id + used, title ? title : set_id, room) < room) return;
    char *cut = row->id + sizeof(row->id) - sizeof "…";   /* too long: it ends in "…", at a whole character */
    while ((*cut & 0xC0) == 0x80) cut--;
    strcpy(cut, "…");
}

static void parse(const char *doc, cat_t *job)
{
    job->nsets = 0;
    json_pick_t *catalogue = json_pick_read(CATALOGUE_PATHS, CATALOGUE_PATH_COUNT, doc, strlen(doc));
    if (!catalogue) {
        snprintf(job->note, sizeof(job->note), "the catalogue did not parse");
        job->phase = FAILED;
        return;
    }
    for (size_t index = 0; index < json_pick_count(catalogue) && job->nsets < SETS_MAX; index++) {
        if (json_pick_path(catalogue, index) != CATALOGUE_SET) {
            continue;
        }
        const char *set_id = json_pick_within(catalogue, index, SET_ID, JSON_STREAM_STRING);
        const char *title = json_pick_within(catalogue, index, SET_TITLE, JSON_STREAM_STRING);
        const char *state = json_pick_within(catalogue, index, SET_STATE, JSON_STREAM_STRING);
        const char *target = json_pick_within(catalogue, index, SET_TARGET, JSON_STREAM_STRING);
        /* Only what a panel can actually follow. A set the store lists as
         * unpublished has no channel and no image; offering it would be
         * offering a button that cannot work. */
        if (!set_id || !(state && !strcmp(state, "published"))) {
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
        if (target && *target && strcmp(target, CONFIG_IDF_TARGET) != 0) {
            continue;
        }
#else
        (void) target;
#endif
        add_set(job, set_id, title);
    }
    json_pick_close(catalogue);

    if (!job->nsets) {
        snprintf(job->note, sizeof(job->note),
                 "the store lists no published set");
    } else {
        char mine[24];
        if (cap_store_set(mine, sizeof(mine))) {
            snprintf(job->note, sizeof(job->note), "%d sets - on %.10s",
                     job->nsets, mine);
        } else {
            snprintf(job->note, sizeof(job->note),
                     "%d sets - this image is uncomposed", job->nsets);
        }
    }
    job->phase = READY;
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

/* ------------------------------------------------------------ the store's apps
 *
 * apps.json is PLG-79's list: per app a url inside the store origin, a byte count and a sha256. It is read with
 * json_stream as it arrives, a row at a time: a row this panel cannot run costs no RAM, so the file has no bound.
 * Hazard: a row starts at its `id` member, which PLG-79 has the store write first in every entry. @req PLG-107 */

#ifdef ESP_PLATFORM
#define CHIP CONFIG_IDF_TARGET
#elif defined(PM_HOST_CHIP)
#define CHIP_TEXT_(chip) #chip
#define CHIP_TEXT(chip) CHIP_TEXT_(chip)
#define CHIP CHIP_TEXT(PM_HOST_CHIP)      /* a host test names a chip; without one every target passes */
#endif

/* The members of an entry this panel reads, in the order of APP_PATHS. */
enum { FIELD_ID, FIELD_KIND, FIELD_VERSION, FIELD_URL, FIELD_BYTES, FIELD_SHA256,
       FIELD_BUNDLE_URL, FIELD_BUNDLE_BYTES, FIELD_BUNDLE_SHA256, FIELD_TARGET, FIELD_REQUIRE };

static const char *const APP_PATHS[] = {
    "/apps/^/id", "/apps/^/kind", "/apps/^/version", "/apps/^/url", "/apps/^/bytes", "/apps/^/sha256",
    "/apps/^/bundle/url", "/apps/^/bundle/bytes", "/apps/^/bundle/sha256", "/apps/^/targets/^", "/apps/^/requires/^",
};

/* What reading apps.json does with each row: list the runnable ones, or find one by id for a tap. */
typedef struct {
    json_stream_t *json;
    char           scratch[sizeof ((store_file_t *) 0)->url + 1];   /* the widest member, and its NUL */
    app_t          row;            /* the row being read; its `file` holds the entry's own url, bytes and sha256 */
    store_file_t   bundle;
    uint16_t       seen;           /* the members of this row read so far, one bit per FIELD_ */
    bool           open, broken, for_chip, caps_unusable;
    bool           misplaced;      /* a member before any id, or twice in one row */
    const char    *wanted;         /* the id a tap installs, or NULL to list */
    cat_t         *job;            /* listing: where runnable rows go */
    int            beyond;         /* listing: runnable rows past APPS_MAX */
    bool           found;          /* finding: the wanted row is closed, its verdict in `refused` */
    const char    *refused;
} apps_reader_t;

/* A JSON string member into `field`; a value of another type or too long for it marks `broken`. */
static void take_text(char *field, size_t room, const char *text, bool is_text, bool *broken)
{
    size_t length = strlen(text);
    if (!is_text || length >= room) {
        *broken = true;
        return;
    }
    memcpy(field, text, length + 1);
}

/* A byte count: a JSON integer from 1 to 2^32 - 1; anything else marks `broken`. */
static void take_count(uint32_t *count, const char *text, bool is_text, bool *broken)
{
    char *end = NULL;
    unsigned long long value = !is_text && text[0] >= '1' && text[0] <= '9' ? strtoull(text, &end, 10) : 0;
    if (end == NULL || *end != '\0' || value > UINT32_MAX) {
        *broken = true;
        return;
    }
    *count = (uint32_t) value;
}

/* Whether a store target name is this chip or a class of it ("esp32s3-4mb-quad" is an esp32s3). */
static bool built_for_chip(const char *target)
{
#ifdef CHIP
    size_t length = strlen(CHIP);
    return !strncmp(target, CHIP, length) && (target[length] == '\0' || target[length] == '-');
#else
    (void) target;
    return true;
#endif
}

/* One `requires` item's capability name ("python ^0.1.0" needs python), appended to the row's comma list. */
static void take_required(apps_reader_t *reader, const char *need, bool is_text)
{
    char *caps = reader->row.caps;
    size_t used = strlen(caps), length = is_text ? strcspn(need, " ") : 0;
    if (length == 0 || length >= 24 || used + length + 2 > sizeof reader->row.caps) {
        reader->caps_unusable = true;
        return;
    }
    snprintf(caps + used, sizeof reader->row.caps - used, "%s%.*s", used ? "," : "", (int) length, need);
    reader->row.network = reader->row.network || !strcmp(caps + used + (used ? 1 : 0), "python-net");
}

/* The row's file: its `bundle` where this panel opens bundles (PLG-126), else the entry's own. */
static void choose_file(apps_reader_t *reader)
{
#if !defined(ESP_PLATFORM) || defined(CONFIG_PANEL_PLUG_BUNDLE)
    if (((reader->seen >> FIELD_BUNDLE_URL) & 7u) != 0 && cap_plugins_can_install("bundle")) {
        reader->row.file = reader->bundle;
    }
#endif
}

/* Whether the row has every member an install needs, each of its type and within its field. */
static bool row_complete(const apps_reader_t *reader)
{
    const app_t *app = &reader->row;
    const store_file_t *file = &app->file;
    return !reader->broken && !file->broken && plain_text(app->id, sizeof app->id) && plain_text(app->kind, sizeof app->kind)
           && (!app->version[0] || plain_text(app->version, sizeof app->version))
           && file->bytes != 0 && strlen(file->sha256) == 64 && file->url[0];
}

/* The row just closed, checked the way a tap will check it: NULL with its url made absolute, or the refusal. */
static const char *row_verdict(apps_reader_t *reader)
{
    choose_file(reader);
    if (!row_complete(reader)) {
        return "the store's entry for this app is incomplete";
    }
    store_file_t *file = &reader->row.file;
    char relative[sizeof file->url];
    memcpy(relative, file->url, sizeof relative);
    if (relative[0] == '/' || strstr(relative, "://") || strstr(relative, "..")                 /* GUARD: inside the origin */
        || snprintf(file->url, sizeof file->url, "%s%s", cap_store_origin(), relative) >= (int) sizeof file->url) {
        return "the store's address for this app leaves the store";
    }
    if (!reader->for_chip) {                                                                    /* GUARD: target */
        return "this app is not built for this chip";
    }
    if (reader->caps_unusable) {
        return "the store's capability list for this app is unusable";
    }
    if (!cap_plugins_can_install(reader->row.caps)) {                                           /* GUARD: capabilities */
        return "this panel does not announce a capability the app needs";
    }
    return NULL;
}

/* A row is whole: list it, or settle the tap's verdict if it is the wanted one. */
static void close_row(apps_reader_t *reader)
{
    reader->open = false;
    const char *refused = row_verdict(reader);
    if (reader->wanted != NULL) {
        reader->found = !strcmp(reader->row.id, reader->wanted);
        reader->refused = refused;
        return;
    }
    cat_t *job = reader->job;
    if (refused != NULL) {
        return;
    }
    if (job->app_count >= APPS_MAX) {                                                           /* GUARD: row bound */
        reader->beyond++;
        return;
    }
    app_row_t *listed = &job->apps[job->app_count++];
    snprintf(listed->id, sizeof listed->id, "%s", reader->row.id);
    snprintf(listed->version, sizeof listed->version, "%s", reader->row.version);
    listed->bytes = reader->row.file.bytes;
    job->network_apps |= (uint8_t) (reader->row.network << (job->app_count - 1));
}

/* An id: close the row before it, then start this one unless the closed row was the wanted one. */
static void open_row(apps_reader_t *reader)
{
    if (reader->open) {
        close_row(reader);
    }
    if (reader->found) {
        return;
    }
    memset(&reader->row, 0, sizeof reader->row);
    memset(&reader->bundle, 0, sizeof reader->bundle);
    reader->seen = 0;
    reader->open = true;
    reader->broken = false;
    reader->caps_unusable = false;
#ifdef CHIP
    reader->for_chip = false;
#else
    reader->for_chip = true;
#endif
}

/* One member of an entry into the row being read. */
static void take_member(apps_reader_t *reader, size_t path, const char *text, bool is_text)
{
    app_t *row = &reader->row;
    store_file_t *file = path >= FIELD_BUNDLE_URL ? &reader->bundle : &row->file;
    switch (path) {
    case FIELD_ID:      take_text(row->id, sizeof row->id, text, is_text, &reader->broken); break;
    case FIELD_KIND:    take_text(row->kind, sizeof row->kind, text, is_text, &reader->broken); break;
    case FIELD_VERSION: take_text(row->version, sizeof row->version, text, is_text, &reader->broken); break;
    case FIELD_URL:
    case FIELD_BUNDLE_URL:    take_text(file->url, sizeof file->url, text, is_text, &file->broken); break;
    case FIELD_BYTES:
    case FIELD_BUNDLE_BYTES:  take_count(&file->bytes, text, is_text, &file->broken); break;
    case FIELD_SHA256:
    case FIELD_BUNDLE_SHA256: take_text(file->sha256, sizeof file->sha256, text, is_text, &file->broken); break;
    case FIELD_TARGET:  reader->for_chip = reader->for_chip || (is_text && built_for_chip(text)); break;
    default:            take_required(reader, text, is_text); break;
    }
}

/* json_stream's callback: an id opens a row; any other member belongs to the open one, once. */
static void on_app_member(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    apps_reader_t *reader = context;
    if (reader->found || reader->misplaced) {
        return;
    }
    if (path == FIELD_ID) {
        open_row(reader);
    }
    if (reader->found) {
        return;
    }
    if (!reader->open || (path < FIELD_TARGET && (reader->seen & (1u << path)))) {              /* GUARD: one row per id */
        reader->misplaced = true;
        return;
    }
    reader->seen |= (uint16_t) (path < FIELD_TARGET ? 1u << path : 0u);
    reader->scratch[length] = '\0';                  /* data is scratch, which keeps a byte for this */
    bool is_text = json_stream_value_is_string(reader->json) && !truncated && strlen(data) == length;
    take_member(reader, path, data, is_text);
}

/* cap_https's sink: feed json_stream until the document is refused or the wanted row is found. */
static bool feed_apps(const void *data, size_t length, void *context)
{
    apps_reader_t *reader = context;
    return json_stream_feed(reader->json, data, length) && !reader->found && !reader->misplaced;
}

/* apps.json from the store through `reader`, or the sentence for why it was not read whole. */
static const char *read_apps(apps_reader_t *reader)
{
    char url[256];
    snprintf(url, sizeof url, "%sapps.json", cap_store_origin());
    reader->json = json_stream_open(APP_PATHS, sizeof APP_PATHS / sizeof APP_PATHS[0], reader->scratch,
                                    sizeof reader->scratch - 1, on_app_member, reader);
    if (reader->json == NULL) {
        return "not enough memory to read the store's app list";
    }
    esp_err_t status = cap_https_get_stream(url, feed_apps, reader);
    bool whole = reader->found || (!reader->misplaced && json_stream_end(reader->json));       /* GUARD: whole document */
    json_stream_close(reader->json);
    reader->json = NULL;
    if (status != ESP_OK) {
        return trouble(status);
    }
    if (!whole) {
        return "the store's app list did not parse";
    }
    if (reader->open) {
        close_row(reader);
    }
    return NULL;
}

/* After the sets: this image's installable apps beside them, into `job`; `apps_note` says why none or not all. */
static void fetch_apps(cat_t *job)
{
    if (!cap_plugins_can_install(NULL)) {
        return;                       /* an image that runs no installable app asks nothing more */
    }
    apps_reader_t *reader = calloc(1, sizeof *reader);
    const char *refused = "not enough memory to read the store's app list";
    if (reader != NULL) {
        reader->job = job;
        refused = read_apps(reader);
    }
    if (refused != NULL) {
        job->app_count = 0;           /* rows read before the failure are not the list */
        job->network_apps = 0;
        snprintf(job->apps_note, sizeof job->apps_note, "%s", refused);
        ESP_LOGW(TAG, "apps.json: %s", refused);
    } else if (reader->beyond > 0) {
        snprintf(job->apps_note, sizeof job->apps_note, "%d more app%s than this panel shows", reader->beyond,
                 reader->beyond == 1 ? "" : "s");
    }
    free(reader);
}

/* One app by id out of a fresh apps.json into `app`: the entry checked as a tap must, or the sentence for why not. */
static const char *fetch_app(const char *id, app_t *app)
{
    apps_reader_t *reader = calloc(1, sizeof *reader);
    if (reader == NULL) {
        return "no memory to ask the store";
    }
    reader->wanted = id;
    const char *refused = read_apps(reader);
    if (refused == NULL) {
        refused = reader->found ? reader->refused : "the store no longer lists this app";
        *app = reader->row;
    }
    free(reader);
    return refused;
}

/* Blocks (an HTTPS fetch of apps.json, then the installer's): the runtime's worker runs it, never the UI task. */
static void install_job(void *context)
{
    install_result_t result;
    snprintf(result.note, sizeof result.note, "refused: no memory to ask the store");
    app_t *app = malloc(sizeof *app);
    if (app != NULL) {
        const char *refused = fetch_app(context, app);
        char why[112] = {0};
        if (refused == NULL && cap_plugins_install(app->id, app->kind, app->file.url, app->file.bytes, app->file.sha256,
                                                   app->version, app->caps, why, sizeof why) != ESP_OK) {
            refused = why[0] ? why : "the installer would not say why";
        }
        if (refused != NULL) {
            snprintf(result.note, sizeof result.note, "refused: %.80s", refused);
        } else {
            snprintf(result.note, sizeof result.note, "installed %.14s - its tile is on the home screen", app->id);
        }
    }
    free(app);
    plug_publish(&result, sizeof result);
}

/* @glass-hazard OTA-3: a failed refetch here used to never clear the job's nsets/sets, so tick() copied stale, still-tappable rows onto a new failure note - found 2026-09-02, confirmed on the real board's up/log on 2026-09-10 and fixed the same day (PLG-20, #457); kept because host/QEMU tests missed it and only glass caught it. See REG-6. */
static void fetch_job(void *arg)
{
    (void) arg;
    char url[256];
    /* device.json, not catalogue.json. The latter is written for a person -
     * provenance, withdrawal reasons, a summary per plugin - and runs to an
     * order of magnitude more than this buffer holds. The store publishes both
     * from one structure in one pass; this is the one addressed to a panel. */
    snprintf(url, sizeof(url), "%sdevice.json", cap_store_origin());

    cat_t *job = calloc(1, sizeof(*job));
    char *doc = malloc(CAT_MAX);
    if (!job || !doc) {
        free(job);
        free(doc);
        cat_t none = { .phase = FAILED, .note = "no memory to ask the store" };
        plug_publish(&none, sizeof(none));
        return;
    }
    size_t got = 0;
    esp_err_t status = STORE_APPS_ONLY ? ESP_OK : cap_https_get(url, doc, CAT_MAX, &got);
    if (status != ESP_OK) {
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
        snprintf(job->note, sizeof(job->note), "%s%s%.52s",
                 trouble(status), why[0] ? " - " : "", why);
        ESP_LOGW(TAG, "%s [%s] (<Redact>%s</Redact>)", job->note, esp_err_to_name(status), url);
        /* A failed fetch is not "the old list, plus a warning": without this,
         * FAILED publishes alongside whatever nsets/sets[] the last good
         * parse() left, and event()'s follow.N bounds check would still
         * accept a tap on a row nobody just offered. Found on a booted panel,
         * tappable and committing cap_store_follow() to a rejected catalogue
         * (a store-remote verification run). @req PLG-20 */
        job->nsets = 0;
        job->phase = FAILED;
    } else if (STORE_APPS_ONLY) {
        job->phase = READY;
    } else {
        doc[got < CAT_MAX ? got : CAT_MAX - 1] = '\0';
        parse(doc, job);
    }
    free(doc);                        /* apps.json streams; device.json's buffer is not held under its TLS */
    if (job->phase == READY) {
        fetch_apps(job);
    }
    /* One publish, at the end. If the app left the screen while the store was
     * answering, the runtime drops this and the panel never flickers a
     * catalogue onto whatever is showing instead. */
    plug_publish(job, sizeof(*job));
    free(job);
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
    snprintf(r->id, sizeof(r->id), "%.*s", (int) sizeof(r->id) - 1, id);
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

/* The board's own half of the document. Its own function because build() crossed complexcheck.py's
 * 100-line gate with it inlined, and because the two halves answer
 * different questions - what images exist, and what this board holds.
 * @req PLG-78 */
static void build_plugs(void)
{
    /* --------------------------------------------- what this board has
     *
     * Drawn only when there is a capability behind it. An image whose panel
     * carries no plugin receiver cannot list, ask or remove anything, and the
     * honest screen for that is the one this plugin has always had - not this
     * one with every control refusing. @req PLG-78 */
    if (cap_plugins_available()) {
        plug_doc_writef(s_w,
                      "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"on this board\","
                      "\"class\":\"head\"},");
        /* `s_read`, not just `!s_nplugs`: view() runs on plug_open(), which is
         * before this screen's first tick(), so on the very first frame the
         * list is empty because nobody has looked yet rather than because the
         * board is. Saying so would be the exact shape of comfortable-but-
         * false sentence this file's header is about. */
        if (!s_nplugs && s_read) {
            plug_doc_writef(s_w,
                          "{\"type\":\"label\",\"width\":\"fill\",\"max-lines\":2,"
                          "\"text-overflow\":\"wrap\","
                          "\"text\":\"this image composes no app, and nothing "
                          "has been pushed here\",\"class\":\"sub\"},");
        }
        for (int i = 0; i < s_nplugs; i++) {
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
            plug_doc_writef(s_w,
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
        plug_doc_writef(s_w,
                      "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"sets\","
                      "\"class\":\"head\"},");
    }
}

/* What a store app's row says under its name. */
static void app_detail(const app_row_t *app, bool on_board, const cap_plugins_status_t *status, char *detail, size_t room)
{
    if (!strcmp(s_installing, app->id)) {
        bool arriving = status->state == CAP_PLUGINS_ARRIVING && status->total > 0 && !strcmp(status->id, app->id);
        snprintf(detail, room, "installing %u%%", arriving ? (unsigned) ((uint64_t) status->written * 100u / status->total) : 0u);
    } else if (on_board) {
        snprintf(detail, room, "installed");
    } else {
        snprintf(detail, room, "%s %u kB", app->version, (unsigned) ((app->bytes + 512u) / 1024u));
    }
}

/* The row's one control, with its leading comma; empty while an install runs. */
static void app_button(const char *id, bool on_board, char *button, size_t room)
{
    button[0] = '\0';
    if (!s_installing[0]) {
        snprintf(button, room,
                 ",{\"type\":\"button\",\"id\":\"pm_%s_%s\",\"width\":72,\"height\":46,\"class\":\"%s\","
                 "\"text\":\"%s\",\"on\":{\"tap\":{\"emit\":\"%s.%s\"}}}",
                 on_board ? "del" : "get", id, on_board ? "danger" : "act",
                 on_board ? "remove" : "install", on_board ? "del" : "get", id);
    }
}

/* The store's apps (PLG-107): a row each, Install or Remove by whether the board holds it. */
static void build_apps(void)
{
    if (!s_ui.app_count && !s_ui.apps_note[0]) {
        return;
    }
    plug_doc_writef(s_w, "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"store apps\",\"class\":\"head\"},");
    if (s_ui.apps_note[0]) {
        plug_doc_writef(s_w, "{\"type\":\"label\",\"width\":\"fill\",\"max-lines\":2,\"text-overflow\":\"wrap\","
                             "\"text\":\"%s\",\"class\":\"sub\"},", s_ui.apps_note);
    }
    cap_plugins_entry_t held[CAP_PLUGINS_MAX];
    size_t held_count = cap_plugins_installed(held, CAP_PLUGINS_MAX);
    cap_plugins_status_t status;
    cap_plugins_status(&status);
    for (int index = 0; index < s_ui.app_count; index++) {
        const app_row_t *app = &s_ui.apps[index];
        bool on_board = false;
        for (size_t slot = 0; slot < held_count && slot < CAP_PLUGINS_MAX; slot++) {
            on_board = on_board || !strcmp(held[slot].id, app->id);
        }
        char detail[40], button[160];
        app_detail(app, on_board, &status, detail, sizeof detail);
        app_button(app->id, on_board, button, sizeof button);
        bool network = (s_ui.network_apps >> index) & 1;   /* @req PLG-150 */
        plug_doc_writef(s_w,
                        "{\"type\":\"row\",\"width\":\"fill\",%s\"align\":\"center\",\"gap\":6,\"class\":\"row\","
                        "\"children\":[{\"type\":\"col\",\"width\":\"fill\",\"children\":["
                        "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"%s\",\"class\":\"name\"},"
                        "{\"type\":\"label\",\"width\":\"fill\",\"text\":\"%s\",\"class\":\"sub\"}%s]}%s]},",
                        network ? "" : "\"height\":58,", app->id, detail,   /* a fixed row clips a wrapped third line */
                        network ? ",{\"type\":\"label\",\"width\":\"fill\",\"max-lines\":2,\"text-overflow\":\"wrap\","
                                  "\"text\":\"can reach your home network and internet\",\"class\":\"sub\"}" : "",
                        button);
    }
}

static void build(void)
{
    plug_doc_writef(s_w,
                  "{\"lumilang\":1,\"id\":\"plugin-manager\","
                  "\"classes\":{"
                  "\"title\":{\"font\":\"body\",\"color\":\"fg\"},"
                  "\"note\":{\"font\":\"caption\",\"color\":\"muted\"},"
                  "\"row\":{\"background-color\":\"surface-1\",\"border-radius\":6,\"padding\":6},"
                  "\"name\":{\"font\":\"label\",\"color\":\"fg\"},"
                  /* Not bare `accent`: it is a mark, not a text token
                   * (lumilang/SPEC.md, "Colour: a token is a name"), and reads at
                   * APCA Lc 65.4 on this page, under a caption's 75. */
                  "\"act\":{\"font\":\"caption\",\"color\":\"on-accent-container\","
                  "\"background-color\":\"accent-container\",\"border-radius\":6},"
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
                  "\"background-color\":\"surface-3\",\"border-radius\":6}},"
                  /* Scrolls: sets plus plugins overflow a 320x240 panel, and
                   * lumilang/SPEC.md scrolls nothing that does not say so - an
                   * unscrolled row past the edge is drawn but untappable. */
                  "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
                  "\"scroll\":\"y\","
                  "\"padding\":6,\"gap\":5,\"children\":[");

    plug_doc_writef(s_w,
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
    plug_doc_writef(s_w,
                  "{\"type\":\"label\",\"id\":\"pm_note\",\"width\":\"fill\","
                  "\"max-lines\":3,\"text-overflow\":\"wrap\","
                  "\"text\":\"{note}\",\"class\":\"note\"},");

    build_plugs();

    for (int i = 0; i < s_ui.nsets; i++) {
        plug_doc_writef(s_w,
                      "{\"type\":\"button\",\"id\":\"set_%s\",\"width\":\"fill\","
                      "\"height\":46,\"class\":\"row\",\"text\":\"", s_ui.sets[i].id);
        plug_doc_write_text(s_w, s_ui.sets[i].id + strlen(s_ui.sets[i].id) + 1);   /* the store's words @req SEC-30 */
        plug_doc_writef(s_w, "\",\"on\":{\"tap\":{\"emit\":\"follow.%d\"}}},", i);
    }

    build_apps();

    plug_doc_write(s_w, "]}}");   /* the writer drops the last row's comma */
}

static void redraw(void)
{
    /* The note is the only thing that changes between most redraws, so it
     * travels as state, patched against the document already up. The list
     * changes only through plug_open(), which asks view() again. */
    plug_doc_writer_t *state = plug_doc_write_begin();
    if (!state) return;
    plug_doc_write(state, "{\"note\":\"");
    plug_doc_write_text(state, s_ui.note);   /* may quote the store or an error @req SEC-30 */
    plug_doc_write(state, "\"}");
    plug_doc_t *parsed = plug_doc_write_end(state, NULL);
    if (parsed) plug_patch_doc(parsed);
}

static const char *view(void)
{
    s_w = plug_view_write_begin();   /* a view: its {note} is an expression, which state's braces are not */
    build();
    const char *v = plug_view_written(s_w);
    s_w = NULL;
    return v;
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

/* Redraw an install's progress in steps of 5 %: each redraw rebuilds the document. */
static void follow_the_install(void)
{
    if (!s_installing[0]) {
        return;
    }
    cap_plugins_status_t status;
    cap_plugins_status(&status);
    unsigned step = status.state == CAP_PLUGINS_ARRIVING && status.total > 0
                  ? (unsigned) ((uint64_t) status.written * 20u / status.total) + 1u : 0u;
    if (step != s_install_step) {
        s_install_step = step;
        rebuild();
    }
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
    if (got && n == sizeof(install_result_t)) {
        snprintf(s_ui.note, sizeof(s_ui.note), "%s", ((const install_result_t *) got)->note);
        s_installing[0] = '\0';
        rebuild();
        return;
    }
    if (!got && s_installing[0] && !plug_working()) {
        /* The screen was left while the job ran, so its answer was dropped: say that, and let the rows show the board. */
        s_installing[0] = '\0';
        snprintf(s_ui.note, sizeof(s_ui.note), "the install ended while this screen was closed");
        rebuild();
        return;
    }
    if (!got && s_ui.phase == FETCHING && !plug_working()) {
        s_ui.phase = IDLE;   /* the screen was left while the store answered, so the list was dropped: the next pass asks again */
        return;
    }
    follow_the_install();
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

/* Whether `id` is a row of the store's list this screen drew; a tap on a row that has moved is ignored. */
static bool is_listed_app(const char *id)
{
    for (int index = 0; index < s_ui.app_count; index++) {
        if (!strcmp(s_ui.apps[index].id, id)) {
            return true;
        }
    }
    return false;
}

static void install_app(const char *id)
{
    if (!is_listed_app(id)) {
        return;
    }
    if (s_installing[0] || plug_working()) {
        snprintf(s_ui.note, sizeof(s_ui.note), "wait for the store - one thing at a time");
    } else {
        snprintf(s_installing, sizeof(s_installing), "%s", id);
        s_install_step = 0;
        if (plug_submit(install_job, s_installing)) {
            snprintf(s_ui.note, sizeof(s_ui.note), "installing %.14s...", id);
        } else {
            s_installing[0] = '\0';
            snprintf(s_ui.note, sizeof(s_ui.note), "could not start the install");
        }
    }
    rebuild();
}

static void remove_app(const char *id)
{
    char why[112] = {0};
    if (!is_listed_app(id) || s_installing[0]) {
        return;
    }
    esp_err_t outcome = cap_plugins_remove(id, why, sizeof(why));
    if (outcome != ESP_OK) {
        snprintf(s_ui.note, sizeof(s_ui.note), "refused: %.80s", why[0] ? why : esp_err_to_name(outcome));
    } else {
        snprintf(s_ui.note, sizeof(s_ui.note), "removed %.14s", id);
    }
    rebuild();
}

/* `get.<id>` and `del.<id>` on the store's apps; false for any other verb. */
static bool app_verb(const char *verb)
{
    if (!strncmp(verb, "get.", 4)) {
        install_app(verb + 4);
    } else if (!strncmp(verb, "del.", 4)) {
        remove_app(verb + 4);
    }
    return !strncmp(verb, "get.", 4) || !strncmp(verb, "del.", 4);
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
    if (app_verb(verb)) {
        return;
    }
    if (!strcmp(verb, "reload") && !s_installing[0]) {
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

/* Install, remove, and follow a firmware channel: a press by hand only (SEC-63). */
static const char *const hand_verbs[] = { "get.", "del.", "rm.", "follow.", NULL };

static const bool own_view = true;   /* every view of this plugin is its own */

const plug_api_t plugin_manager_api = {
    .hand_verbs = hand_verbs,
    .own_view = &own_view,
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
