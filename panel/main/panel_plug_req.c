/* @req PLG-77 - see panel_plug_req.h for what this file is and is not. */
#include "panel_plug_req.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "plug.h"
#include "plug_request.h"
#include "panel_plug_mqtt.h"
#include "store_url.h"   /* PANEL_TARGET - this chip, or NULL off the toolchain */

static const char *TAG = "plugreq";

/* The two vocabularies that must not drift. A plugin sees CAP_PLUGINS_*
 * (cap_plugins.h, which this file must not include - it ships with the
 * capability and is absent from an image composed without it); PluginFS sees
 * PLUGINFS_*; plug_request.c restates the id length for a host `cc` that has
 * neither. This is the one file that can see two of the three, so it is where
 * the check goes. The capability's own constants are asserted against on the
 * plugin side of the seam instead - nothing crosses it but char buffers whose
 * length each side passes with them, which is why that drift is survivable and
 * this one is not. */
_Static_assert(PLUG_REQUEST_ID_LEN == PLUGINFS_PLUGIN_ID_LEN,
               "plug_request.c's restated id length has drifted from PluginFS's");
_Static_assert(PLUG_REQUEST_VERSION_LEN == PLUGINFS_VERSION_LEN,
               "plug_request.c's restated version length has drifted from PluginFS's");

static struct {
    bool                 bound;
    panel_plug_req_say_t say;
    void                *ctx;
    plug_request_t       req;
} s;

/* What the board knows right now, assembled for plug_request.c - which has no
 * way to ask any of it. `installed` and `arriving` are both about the id the
 * request named, so both are answered against s.req.id rather than in general. */
static plug_request_world_t world(char *arriving_id, size_t n,
                                  uint32_t *written, uint32_t *total)
{
    plug_request_world_t w = {0};
    arriving_id[0] = '\0';
    w.arriving = panel_plug_mqtt_arriving(arriving_id, n, written, total);
    w.arriving_id = arriving_id;

    panel_plug_mqtt_entry_t held[PANEL_PLUG_MQTT_LIST_MAX];
    size_t got = panel_plug_mqtt_list(held, PANEL_PLUG_MQTT_LIST_MAX);
    if (got > PANEL_PLUG_MQTT_LIST_MAX) {
        got = PANEL_PLUG_MQTT_LIST_MAX;
    }
    for (size_t i = 0; i < got; i++) {
        if (!strncmp(held[i].id, s.req.id, sizeof(held[i].id))) {
            w.installed = true;
            snprintf(w.version, sizeof(w.version), "%s", held[i].version);
            w.length = held[i].length;
            break;
        }
    }
    return w;
}

/* The version of `id` this board already carries, for the request's `have`
 * field. Storage first and the linked set second, because they answer
 * different questions and only one of them is what a push would replace: an id
 * on storage is bytes somebody pushed, and its version is what they pushed. An
 * id only in this image's own table has the version the composer wrote. Empty
 * for an id this board has never seen, which is exactly the difference between
 * "update me" and "install this" for whoever reads the request. */
static void have_version(const char *id, char *out, size_t n)
{
    out[0] = '\0';
    panel_plug_mqtt_entry_t held[PANEL_PLUG_MQTT_LIST_MAX];
    size_t got = panel_plug_mqtt_list(held, PANEL_PLUG_MQTT_LIST_MAX);
    if (got > PANEL_PLUG_MQTT_LIST_MAX) {
        got = PANEL_PLUG_MQTT_LIST_MAX;
    }
    for (size_t i = 0; i < got; i++) {
        if (!strncmp(held[i].id, id, sizeof(held[i].id))) {
            snprintf(out, n, "%s", held[i].version);
            return;
        }
    }
    const plug_entry_t *p = plug_find(id);
    if (p != NULL && p->version != NULL) {
        snprintf(out, n, "%s", p->version);
    }
}

/* ------------------------------------------ what the capability is handed */

static bool nth(size_t i, char *id, size_t idn, char *version, size_t vern,
                uint32_t *length)
{
    /* Re-read per entry rather than snapshotted into static storage. Eight
     * entries is PluginFS's own ceiling, so the cost is a stack array and a
     * short loop, and the alternative would be ~288 bytes of internal DRAM
     * held forever for a list that is redrawn from scratch anyway (MEA-1).
     * The consequence is honest and worth naming: a push that lands between
     * two of these calls can move an entry, so a list read while a transfer is
     * finishing may repeat or miss one. It is a screen; the next redraw is
     * correct. */
    panel_plug_mqtt_entry_t held[PANEL_PLUG_MQTT_LIST_MAX];
    size_t got = panel_plug_mqtt_list(held, PANEL_PLUG_MQTT_LIST_MAX);
    if (got > PANEL_PLUG_MQTT_LIST_MAX) {
        got = PANEL_PLUG_MQTT_LIST_MAX;
    }
    if (i >= got) {
        return false;
    }
    snprintf(id, idn, "%s", held[i].id);
    snprintf(version, vern, "%s", held[i].version);
    *length = held[i].length;
    return true;
}

static const char *ask(const char *id)
{
    if (!panel_plug_mqtt_available()) {
        return "this image carries no plugin receiver, so a push could not "
               "arrive even if somebody sent one";
    }
    if (s.say == NULL) {
        return "no broker session to ask on";
    }
    char     arriving_id[PLUGINFS_PLUGIN_ID_LEN];
    uint32_t written = 0, total = 0;
    plug_request_world_t w = world(arriving_id, sizeof(arriving_id), &written, &total);

    const char *why = plug_request_open(&s.req, &w, id, esp_timer_get_time());
    if (why != NULL) {
        return why;
    }

    plug_request_world_t now = world(arriving_id, sizeof(arriving_id), &written, &total);
    plug_request_baseline(&s.req, &now);

    char have[PLUGINFS_VERSION_LEN];
    have_version(s.req.id, have, sizeof(have));
    char line[192];
    plug_request_line(line, sizeof(line), s.req.id, have, g_plug_set_id,
                      PANEL_TARGET);
    if (!s.say(s.ctx, line)) {
        plug_request_clear(&s.req);
        return "not connected to the broker, so nothing was sent";
    }
    ESP_LOGW(TAG, "asked for '%s' on up/plug/request: %s", s.req.id, line);
    return NULL;
}

static const char *drop(const char *id)
{
    /* Static because the capability's seam hands back a sentence rather than
     * copying one, and the caller reads it after this returns. Safe as a
     * single buffer because every caller is the UI task - this is what a tap
     * on the panel reaches, and nothing else calls it. */
    static char why[120];
    if (!panel_plug_mqtt_remove(id, why, sizeof(why))) {
        return why;
    }
    if (s.req.open && !strncmp(s.req.id, id, sizeof(s.req.id))) {
        plug_request_clear(&s.req);
    }
    return NULL;
}

static bool asked(char *id, size_t idn, char *state, size_t staten,
                  uint32_t *written, uint32_t *total)
{
    char     arriving_id[PLUGINFS_PLUGIN_ID_LEN];
    uint32_t w_written = 0, w_total = 0;
    plug_request_world_t w = world(arriving_id, sizeof(arriving_id), &w_written, &w_total);

    plug_request_state_t st = plug_request_state(&s.req, &w, esp_timer_get_time());
    if (st == PLUG_REQUEST_NONE) {
        return false;
    }
    snprintf(id, idn, "%s", s.req.id);
    snprintf(state, staten, "%s", plug_request_state_name(st));
    *written = (st == PLUG_REQUEST_ARRIVING) ? w_written : 0;
    *total   = (st == PLUG_REQUEST_ARRIVING) ? w_total : 0;
    return true;
}

/* Defined by cap_plugins, when a set asked for the `plugins` capability.
 * Declared here rather than included, and weak, for the reason main.c's own
 * cap_store_provide() declaration states: the header ships with the capability
 * and is absent from an image composed without it. */
__attribute__((weak)) void cap_plugins_provide(
    bool (*nth)(size_t i, char *id, size_t idn, char *version, size_t vern,
                uint32_t *length),
    const char *(*ask)(const char *id),
    const char *(*drop)(const char *id),
    bool (*asked)(char *id, size_t idn, char *state, size_t staten,
                  uint32_t *written, uint32_t *total));

void panel_plug_req_bind(panel_plug_req_say_t say, void *ctx)
{
    if (s.bound) {
        return;
    }
    s.bound = true;
    s.say = say;
    s.ctx = ctx;
    /* Registered only on a board whose image actually carries the receiver.
     * Everything below would answer safely without that check - the list is
     * empty, the ask and the drop refuse by name - but "safely" is not the
     * same as "usefully": a capability that reports itself available and then
     * refuses every call is a screen full of controls that cannot work, and
     * cap_plugins_available() exists precisely so a screen can leave the whole
     * subject out instead. The structural gate stays where the flash write is
     * (PANEL_MQTT_PLUG, panel_plug_mqtt.c); asking for a push writes nothing
     * and opens nothing, so it needs no second one of its own. */
    if (cap_plugins_provide && panel_plug_mqtt_available()) {
        cap_plugins_provide(nth, ask, drop, asked);
    }
}
