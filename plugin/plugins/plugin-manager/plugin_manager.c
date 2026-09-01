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
 * Threading. The fetch runs on its own task because an HTTPS round trip on the
 * UI thread is a panel that stops drawing for a second and a half. The task
 * leaves a result behind and tick() - which runs on the UI task - is what
 * notices and redraws. That split is the reason tick() exists.
 */
/* @req PLG-1 */
/* @req PLG-2 */
/* @req OTA-3 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

static char s_cat[CAT_MAX];
static char s_view[VIEW_MAX];
static char s_state[192];

/* What the fetch task leaves behind. Written by the fetch task, read by the UI
 * task in tick(); a single word each, one writer, one reader. */
typedef enum { IDLE, FETCHING, READY, FAILED } phase_t;
static volatile phase_t s_phase = IDLE;
static volatile bool    s_dirty;          /* the UI has not drawn the latest */
static char             s_note[96];       /* the sentence under the title */

/* One row per published set, parsed out of the catalogue so the view builder
 * does not have to re-walk the JSON on every redraw. */
typedef struct {
    char id[24];
    char title[32];
    char url[192];
} set_row_t;
static set_row_t s_sets[SETS_MAX];
static int       s_nsets;

/* --------------------------------------------------------------- the fetch */

static void parse(void)
{
    s_nsets = 0;
    cJSON *j = cJSON_Parse(s_cat);
    if (!j) {
        snprintf(s_note, sizeof(s_note), "the catalogue did not parse");
        s_phase = FAILED;
        return;
    }
    cJSON *sets = cJSON_GetObjectItem(j, "sets");
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, sets) {
        if (s_nsets >= SETS_MAX) {
            break;
        }
        cJSON *sid = cJSON_GetObjectItem(it, "id");
        cJSON *ttl = cJSON_GetObjectItem(it, "title");
        cJSON *st  = cJSON_GetObjectItem(it, "state");
        /* Only what a panel can actually follow. A set the store lists as
         * unpublished has no channel and no image; offering it would be
         * offering a button that cannot work. */
        if (!cJSON_IsString(sid) ||
            !(cJSON_IsString(st) && !strcmp(st->valuestring, "published"))) {
            continue;
        }
        set_row_t *r = &s_sets[s_nsets++];
        snprintf(r->id, sizeof(r->id), "%s", sid->valuestring);
        snprintf(r->title, sizeof(r->title), "%s",
                 cJSON_IsString(ttl) ? ttl->valuestring : sid->valuestring);
        /* Built from the parsed JSON rather than from r->id: source and
         * destination inside one struct is an overlap the compiler cannot rule
         * out, and it refuses the call rather than let it be safe by accident
         * of layout. */
        snprintf(r->url, sizeof(r->url), "%ssets/%s/firmware.json",
                 cap_store_origin(), sid->valuestring);
    }
    cJSON_Delete(j);

    if (!s_nsets) {
        snprintf(s_note, sizeof(s_note), "the store lists no published set");
    } else {
        char mine[24];
        if (cap_store_set(mine, sizeof(mine))) {
            snprintf(s_note, sizeof(s_note), "%d sets - on %.10s",
                     s_nsets, mine);
        } else {
            snprintf(s_note, sizeof(s_note), "%d sets - this image is uncomposed",
                     s_nsets);
        }
    }
    s_phase = READY;
}

static void fetch_task(void *arg)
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
        /* Named, not swallowed. "the store is unreachable" and "the store sent
         * something too big" are different problems for whoever is standing at
         * the panel, and only one of them is fixed by waiting. */
        snprintf(s_note, sizeof(s_note), "%s: %s",
                 err == ESP_ERR_INVALID_SIZE ? "catalogue too large"
                                             : "store unreachable",
                 esp_err_to_name(err));
        ESP_LOGW(TAG, "%s (%s)", s_note, url);
        s_phase = FAILED;
    } else {
        s_cat[got < CAT_MAX ? got : CAT_MAX - 1] = '\0';
        parse();
    }
    s_dirty = true;
    vTaskDelete(NULL);
}

static void start_fetch(void)
{
    if (s_phase == FETCHING) {
        return;
    }
    s_phase = FETCHING;
    snprintf(s_note, sizeof(s_note), "asking the store...");
    s_dirty = true;
    /* 5 KB: the TLS handshake is the tall part of this stack, not the JSON. */
    if (xTaskCreate(fetch_task, "store", 5120, NULL, 4, NULL) != pdPASS) {
        snprintf(s_note, sizeof(s_note), "could not start the fetch");
        s_phase = FAILED;
        s_dirty = true;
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
                  "\"on\":{\"tap\":{\"emit\":\"reload\"}}},"
                  "{\"t\":\"button\",\"id\":\"pm_home\",\"w\":52,\"h\":36,"
                  "\"s\":\"act\",\"text\":\"home\","
                  "\"on\":{\"tap\":{\"emit\":\"home\"}}}]},");

    /* The note is bound rather than baked in, so a state-only refresh can
     * change "asking the store..." to a result without rebuilding the list. */
    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"t\":\"label\",\"id\":\"pm_note\","
                  "\"text\":{\"$\":\"note\"},\"s\":\"note\"},");

    for (int i = 0; i < s_nsets && n < VIEW_MAX - 256; i++) {
        n += snprintf(s_view + n, VIEW_MAX - n,
                      "{\"t\":\"button\",\"id\":\"set_%s\",\"w\":\"fill\","
                      "\"h\":46,\"s\":\"row\",\"text\":\"%s\","
                      "\"on\":{\"tap\":{\"emit\":\"follow.%d\"}}},",
                      s_sets[i].id, s_sets[i].title, i);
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
    snprintf(s_state, sizeof(s_state), "{\"note\":\"%s\"}", s_note);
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
    snprintf(s_note, sizeof(s_note), "tap reload to ask the store");
    return ESP_OK;
}

/* Opened: ask the store, so the panel shows what is on offer without anyone
 * having to know there is a reload button. */
static void tick(void)
{
    if (s_phase == IDLE) {
        start_fetch();
        return;
    }
    if (s_dirty) {
        s_dirty = false;
        if (s_phase == READY) {
            /* The set list changed, so the document has to be rebuilt rather
             * than restated - plug_refresh carries state, not structure. The
             * redraw after it is not redundant: opening renders with no state,
             * so the note would come back empty from its binding and the panel
             * would show a list with nothing saying where it came from. */
            plug_open("plugin-manager");
            redraw();
        } else {
            redraw();
        }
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
        s_phase = IDLE;
        return;
    }
    if (!strncmp(verb, "follow.", 7)) {
        int i = atoi(verb + 7);
        if (i < 0 || i >= s_nsets) {
            return;
        }
        char why[96] = {0};
        esp_err_t err = cap_store_follow(s_sets[i].url, why, sizeof(why));
        if (err == ESP_OK) {
            /* Deliberately not "installing". Nothing is being installed yet:
             * the panel is now following a different channel and the update
             * happens when the watch task next looks. Saying "installing"
             * would describe a progress bar that does not exist. */
            snprintf(s_note, sizeof(s_note),
                     "following %.10s",
                     s_sets[i].id);
        } else {
            /* `why` is as long as this buffer on its own, so the prefix has
             * to be paid for out of it rather than added to it. */
            snprintf(s_note, sizeof(s_note), "refused: %.80s",
                     why[0] ? why : esp_err_to_name(err));
        }
        redraw();
        return;
    }
}

static void stop(void)
{
    /* The fetch task, if one is in flight, owns s_cat until it exits. It is
     * left to finish rather than cancelled: it writes only into buffers this
     * plugin owns, and killing a task mid-TLS is how a socket gets leaked. */
    s_dirty = false;
}

const plug_api_t plugin_manager_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
