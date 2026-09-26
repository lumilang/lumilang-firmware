/*
 * lumilang-remote - the panel renders a server's LumiLang document (#889).
 *
 *     dn/lumilang/doc    retained, replaces      up/lumilang/emit    every emit
 *     dn/lumilang/state  retained, replaces      up/lumilang/report  retained outcome
 *     dn/lumilang/patch  live top-level merge
 *
 * Messages land on mqtt-link's task; the UI task takes them in view()/tick().
 */
/* @req PLG-94 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "plug.h"
#include "remote_json.h"

#define DOC_MAX   16384   /* CAP_WASM_TEXT_MAX: the largest view any app hands over */
#define STATE_MAX 4096
#define PATCH_MAX 1024

extern const char wait_view[] asm("_binary_wait_lumi_json_start");

/* Handed from the MQTT task to the UI task, under the critical section. */
static char *s_box_doc, *s_box_state;
static volatile bool s_box_fresh;   /* read unlocked as a hint, then taken locked */

/* MQTT task only: the state as the server has left it. */
static char *s_net_state;

/* UI task only. No copy of a document is kept once it has rendered: the
 * renderer's parsed tree is the copy, and DEV-9's revert comes from it.
 * @req CAP-5 */
static char *s_doc;        /* a document not yet rendered, or NULL */
static bool  s_server;     /* a server document is up, or on its way up */
static bool  s_repaint;    /* the next redraw needs view(), not only state */
static char *s_state;
static bool  s_link, s_unreported, s_refreshing, s_dirty;
static unsigned s_dropped;
static char s_id[40];      /* the document on the glass, as emits name it */

static void report_json(const char *json)
{
    cap_mqtt_publish("lumilang/report", json, strlen(json), 0, true);
}

static void refuse(const char *what, const char *why, size_t bytes)
{
    char json[96];
    snprintf(json, sizeof(json),
             "{\"t\":\"refused\",\"what\":\"%s\",\"why\":\"%s\",\"bytes\":%u}",
             what, why, (unsigned) bytes);
    report_json(json);
}

/* Swap one pointer into the box; whatever it replaced is freed here. */
static void box_put(char **slot, char *v)
{
    cap_control_critical_enter();
    char *old = *slot;
    *slot = v;
    s_box_fresh = true;
    cap_control_critical_exit();
    free(old);
}

static void on_doc(const char *leaf, char *msg, size_t n)
{
    (void) leaf;
    if (!msg) {
        refuse("doc", n > DOC_MAX ? "too_large" : "no_memory", n);
        return;
    }
    box_put(&s_box_doc, msg);   /* "" is a cleared retain: the placeholder */
}

/* `state` replaces the kept state, `patch` merges into it; either way the UI
 * task gets a copy of the whole. */
static void on_state(const char *leaf, char *msg, size_t n)
{
    bool patch = !strcmp(leaf, "lumilang/patch");
    if (!msg) {
        refuse(patch ? "patch" : "state",
               n > (patch ? PATCH_MAX : STATE_MAX) ? "too_large" : "no_memory", n);
        return;
    }
    char *next = rj_merge(patch ? s_net_state : NULL, n ? msg : "{}");   /* "": cleared */
    free(msg);
    char *copy = next ? strdup(next) : NULL;
    if (!copy) {
        free(next);
        refuse(patch ? "patch" : "state", next ? "no_memory" : "parse", n);
        return;
    }
    free(s_net_state);
    s_net_state = next;
    box_put(&s_box_state, copy);
}

/* The UI task's side of the box. True when anything changed. */
static bool take_mail(void)
{
    if (!s_box_fresh) {
        return false;
    }
    cap_control_critical_enter();
    char *doc = s_box_doc, *state = s_box_state;
    s_box_doc = s_box_state = NULL;
    s_box_fresh = false;
    cap_control_critical_exit();
    if (doc) {
        free(s_doc);
        s_doc = doc[0] ? doc : NULL;
        s_unreported = s_server = s_doc != NULL;
        s_repaint = true;
        if (!s_doc) {   /* a cleared retain: back to the placeholder */
            free(doc);
            s_id[0] = '\0';
        }
    }
    if (state) {
        free(s_state);
        s_state = state;
    }
    return true;
}

/* The state a render gets: the server's, with `sys_link` over it, and the
 * device id while the placeholder shows. */
static char *render_state(void)
{
    char sys[96];
    snprintf(sys, sizeof(sys), "{\"sys_link\":\"%s\"%s%s%s}",
             s_link ? "up" : "down", s_server ? "" : ",\"sys_id\":\"",
             s_server ? "" : cap_mqtt_id(), s_server ? "" : "\"");
    return rj_merge(s_state, sys);
}

static void refresh(void)
{
    char *state = render_state();
    s_refreshing = true;
    if (s_repaint) {
        plug_refresh(state);
    } else {
        plug_patch(state);
    }
    s_repaint = s_refreshing = false;
    free(state);
}

/* After a render of a new document: say what was built, or revert. */
static void report(void)
{
    const char *counts = "";
    esp_err_t err = plug_render_result(&counts);
    char id[sizeof(s_id)] = "";
    rj_string(s_doc, "id", id, sizeof(id));
    s_unreported = false;
    size_t bytes = strlen(s_doc);
    free(s_doc);
    s_doc = NULL;
    if (err != ESP_OK) {
        refuse("doc", "render", bytes);   /* the renderer put the last one back */
        s_server = s_id[0] != '\0';
        return;
    }
    memcpy(s_id, id, sizeof(s_id));
    char json[224];
    snprintf(json, sizeof(json), "{\"t\":\"built\",\"id\":\"%s\"%s%s}", id,
             counts[0] ? "," : "", counts);
    report_json(json);
}

/* Reopened after the server's document left the glass: nothing holds it any
 * more, so the broker's retained copy is asked for again. */
static void ask_again(void)
{
    s_server = false;
    s_id[0] = '\0';
    cap_mqtt_unsubscribe(on_doc);
    if (!cap_mqtt_subscribe("lumilang/doc", DOC_MAX, on_doc)) {
        refuse("doc", "resubscribe", 0);
    }
}

static const char *view(void)
{
    take_mail();
    if (!s_refreshing) {
        s_dirty = true;   /* the runtime opened us with no state: paint again */
    }
    if (s_server && !s_doc) {
        if (plug_view_on_glass()) {
            return plug_view_keep;
        }
        ask_again();
    }
    return s_doc ? s_doc : wait_view;
}

static void tick(void)
{
    bool link = cap_mqtt_connected();
    bool changed = take_mail() || link != s_link || s_dirty;
    s_link = link;
    s_dirty = false;
    if (changed) {
        refresh();
    }
    if (s_unreported) {
        report();
    }
}

static void emit(const char *verb, const char *value)
{
    char v[64], json[192];
    cap_control_json_safe(v, sizeof(v), verb);
    int n = snprintf(json, sizeof(json), "{\"doc\":\"%s\",\"v\":\"%s\"%s%s",
                     s_id, v, value ? ",\"value\":" : "", value ? value : "");
    if (s_dropped) {
        n += snprintf(json + n, sizeof(json) - n, ",\"dropped\":%u", s_dropped);
    }
    snprintf(json + n, sizeof(json) - n, "}");
    if (cap_mqtt_publish("lumilang/emit", json, strlen(json), 0, false)) {
        s_dropped = 0;
    } else {
        s_dropped++;
    }
}

static void event(const char *verb)
{
    emit(verb, NULL);
}

static void event_value(const char *verb, int32_t value)
{
    char num[16];
    snprintf(num, sizeof(num), "%ld", (long) value);
    emit(verb, num);
}

static esp_err_t init(void)
{
    bool ok = cap_mqtt_subscribe("lumilang/doc", DOC_MAX, on_doc) &&
              cap_mqtt_subscribe("lumilang/state", STATE_MAX, on_state) &&
              cap_mqtt_subscribe("lumilang/patch", PATCH_MAX, on_state);
    if (!ok) {
        cap_mqtt_unsubscribe(on_doc);
        cap_mqtt_unsubscribe(on_state);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void stop(void)
{
    s_dirty = true;   /* the next open paints with state again */
}

const plug_api_t lumilang_remote_api = {
    .init        = init,
    .view        = view,
    .event       = event,
    .event_value = event_value,
    .stop        = stop,
    .tick        = tick,
};
