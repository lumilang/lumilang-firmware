/* @req PLG-77 - see panel_plug_req.h for what this file is and is not. */
#include "panel_plug_req.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "lumilang.h"
#include "plug.h"
#include "plug_request.h"
#include "panel_ota_mqtt.h"
#include "panel_plug_mqtt.h"
#include "store_url.h"   /* PANEL_TARGET - this chip, or NULL off the toolchain */

static const char *TAG = "plugreq";

/* The two restated constants that must not drift, checked where both of their
 * originals are visible. A plugin's own CAP_PLUGINS_* cannot be checked here -
 * cap_plugins.h ships with the capability and is absent from an image composed
 * without it - and cap_plugins.h says so itself, along with why the seam's
 * shape makes that drift truncate rather than overrun. */
_Static_assert(PLUG_REQUEST_ID_LEN == PLUGINFS_PLUGIN_ID_LEN,
               "plug_request.c's restated id length has drifted from PluginFS's");
_Static_assert(PLUG_REQUEST_VERSION_LEN == PLUGINFS_VERSION_LEN,
               "plug_request.c's restated version length has drifted from PluginFS's");
_Static_assert(PLUG_REQUEST_WAIT_US == 2 * PANEL_MQTT_STALE_US,
               "the request wait is documented as two stale-push intervals; "
               "one of the two has moved");

static struct {
    bool                 bound;
    panel_plug_req_say_t say;
    void                *ctx;
    plug_request_t       req;
} s;

/* What the board knows about `id` right now, assembled for plug_request.c -
 * which has no way to ask any of it. `id` is passed rather than read off
 * s.req, because the two callers are asking about different ids: ask() is
 * asking whether the request that is *already* open is still live, and asked()
 * is asking where that same one has got to. Both happen to be s.req.id today;
 * naming it at the call site is what keeps that a fact rather than a
 * coincidence.
 *
 * `written`/`total` may be NULL for a caller that only wants the state. */
static plug_request_world_t world(const char *id, char *arriving_id, size_t n,
                                  uint32_t *written, uint32_t *total)
{
    uint32_t ignored_written = 0, ignored_total = 0;
    plug_request_world_t w = {0};
    arriving_id[0] = '\0';
    w.arriving = panel_plug_mqtt_arriving(arriving_id, n,
                                          written ? written : &ignored_written,
                                          total ? total : &ignored_total);
    w.arriving_id = arriving_id;
    panel_plug_mqtt_entry_t held;
    w.installed = panel_plug_mqtt_find(id, &held);
    if (w.installed) {
        snprintf(w.version, sizeof(w.version), "%s", held.version);
        w.length = held.length;
    }
    return w;
}

/* The version of `id` this board already carries, for the request's `have`
 * field. Storage first and the linked set second, because they answer
 * different questions and only one of them is what a push would replace: an id
 * on storage is bytes somebody pushed, and its version is what they pushed. An
 * id only in this image's own table has the version the composer wrote. Empty
 * for an id this board has never seen, which is exactly the difference between
 * "update me" and "install this" for whoever reads the request.
 *
 * Escaped on the way out. Unlike the id - which plug_request_id_ok() refuses
 * outright, at the receiver and here alike - a version off the wire is
 * validated for length only (panel_plug_mqtt.c's parse_begin_header), and this
 * string is about to be interpolated into a published JSON object with a bare
 * %s. lumilang_json_escape() is what every other caller-supplied string in this
 * tree passes through before reaching a line like that, ctrl_channel.c's own
 * @@PLUGLIST included. */
static void have_version(const char *id, char *out, size_t n)
{
    out[0] = '\0';
    panel_plug_mqtt_entry_t held;
    const char *raw = NULL;
    const plug_entry_t *p = NULL;
    if (panel_plug_mqtt_find(id, &held)) {
        raw = held.version;
    } else if ((p = plug_find(id)) != NULL) {
        raw = p->version;
    }
    if (raw != NULL) {
        lumilang_json_escape(out, n, raw);
    }
}

/* ------------------------------------------ what the capability is handed */

static size_t list(char *ids, size_t idn, char *versions, size_t vern,
                   uint32_t *lengths, size_t max)
{
    /* One read, one lock, one walk - the shape panel_plug_mqtt_list() already
     * has, passed straight through. The arrays are the caller's and each
     * carries its own stride, so nothing here has to know the type on the
     * other side of the seam. */
    panel_plug_mqtt_entry_t held[PANEL_PLUG_MQTT_LIST_MAX];
    size_t got = panel_plug_mqtt_list(held, PANEL_PLUG_MQTT_LIST_MAX);
    size_t have = got < PANEL_PLUG_MQTT_LIST_MAX ? got : PANEL_PLUG_MQTT_LIST_MAX;
    for (size_t i = 0; i < have && i < max; i++) {
        snprintf(ids + i * idn, idn, "%s", held[i].id);
        snprintf(versions + i * vern, vern, "%s", held[i].version);
        lengths[i] = held[i].length;
    }
    return got;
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
    char arriving_id[PLUGINFS_PLUGIN_ID_LEN];
    plug_request_world_t w = world(s.req.id, arriving_id, sizeof(arriving_id),
                                   NULL, NULL);

    const char *why = plug_request_open(&s.req, &w, id, esp_timer_get_time());
    if (why != NULL) {
        return why;
    }

    plug_request_world_t now = world(s.req.id, arriving_id, sizeof(arriving_id),
                                     NULL, NULL);
    plug_request_baseline(&s.req, &now);

    char have[PLUGINFS_VERSION_LEN * 6 + 1];
    have_version(s.req.id, have, sizeof(have));
    char line[256];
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
    /* Before anything is read. A board where nobody has tapped "ask" is the
     * steady state and the state this screen sits in for its whole life, and
     * everything below takes the receiver's lock - the same lock the MQTT task
     * holds across a flash write. Answering "nothing asked" from one bool
     * keeps a screen that redraws at the panel's own rate from queueing behind
     * a push it is not even waiting for. */
    if (!s.req.open) {
        return false;
    }

    char     arriving_id[PLUGINFS_PLUGIN_ID_LEN];
    uint32_t w_written = 0, w_total = 0;
    plug_request_world_t w = world(s.req.id, arriving_id, sizeof(arriving_id),
                                   &w_written, &w_total);

    plug_request_state_t st = plug_request_state(&s.req, &w, esp_timer_get_time());
    if (st == PLUG_REQUEST_NONE) {
        return false;
    }
    snprintf(id, idn, "%s", s.req.id);
    snprintf(state, staten, "%s", plug_request_state_name(st));
    /* Handed over as the receiver reported them. Whether they mean anything in
     * this state is the capability's own rule, stated once there. */
    *written = w_written;
    *total   = w_total;
    return true;
}

/* Defined by cap_plugins, when a set asked for the `plugins` capability.
 * Declared here rather than included, and weak, for the reason main.c's own
 * cap_store_provide() declaration states: the header ships with the capability
 * and is absent from an image composed without it. */
__attribute__((weak)) void cap_plugins_provide(
    size_t (*list)(char *ids, size_t idn, char *versions, size_t vern,
                   uint32_t *lengths, size_t max),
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
}

void panel_plug_req_publish(void)
{
    /* Registered only on a board whose image actually carries the receiver.
     * Everything above would answer safely without that check - the list is
     * empty, the ask and the drop refuse by name - but "safely" is not the
     * same as "usefully": a capability that reports itself available and then
     * refuses every call is a screen full of controls that cannot work, and
     * cap_plugins_available() exists precisely so a screen can leave the whole
     * subject out instead - and `s.bound` for the same reason: an image with
     * no broker URI never binds a sink, so nothing could be asked for there.
     * The structural gate stays where the flash write is
     * (PANEL_MQTT_PLUG, panel_plug_mqtt.c); asking for a push writes nothing
     * and opens nothing, so it needs no second one of its own. */
    if (cap_plugins_provide && panel_plug_mqtt_available() && s.bound) {
        cap_plugins_provide(list, ask, drop, asked);
    }
}
