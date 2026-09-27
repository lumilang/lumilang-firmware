/*
 * lumilang-remote - the panel renders a server's LumiLang document (#889).
 *
 *     dn/lumilang/doc    retained, replaces      up/lumilang/emit    every emit
 *     dn/lumilang/state  retained, replaces      up/lumilang/report  retained outcome
 *     dn/lumilang/patch  live top-level merge
 *
 * All three are parsed as their pieces arrive, and a patch is merged into the
 * state as trees: no text of any of them is held. @req CAP-6
 *
 * mqtt-link's retained up/announce says `"remote":true` for a set with
 * this plugin in it (DEV-18).
 *
 * Messages land on mqtt-link's task; the UI task takes them in view()/tick().
 */
/* @req PLG-94 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "plug.h"


extern const char wait_view[] asm("_binary_wait_lumi_json_start");
extern const plug_api_t lumilang_remote_api;

/* Handed from the MQTT task to the UI task, under the critical section. A
 * document arrives parsed; `s_box_clear` is a cleared retain. `s_box_state`
 * is a whole state when `s_box_whole`, else the patches not yet taken,
 * folded into one. */
static plug_doc_t *s_box_doc;
static bool s_box_clear;
static plug_doc_t *s_box_state;
static bool s_box_whole;
static volatile bool s_box_fresh;   /* read unlocked as a hint, then taken locked */

/* MQTT task only: what is being read from its pieces, a document, a state
 * and a patch - no copy of any text is made. @req CAP-6 */
static plug_doc_reader_t *s_reader, *s_state_reader, *s_patch_reader;

/* UI task only. No copy of a document is kept once it has rendered: the
 * renderer's parsed tree is the copy, and DEV-9's revert comes from it.
 * @req CAP-5 */
static plug_doc_t *s_doc;  /* a document not yet handed to the renderer, or NULL */
static bool  s_server;     /* a server document is up, or on its way up */
static bool  s_repaint;    /* the next redraw needs view(), not only state */
static plug_doc_t *s_state;   /* the server's state, as the UI task has taken it */
static bool  s_link, s_unreported, s_refreshing, s_dirty;
static unsigned s_dropped;
static char s_id[40];      /* the document on the glass, as emits name it */
static char s_next_id[40]; /* the document last handed over, until reported */
static size_t s_next_bytes;

static void report_json(const char *json)
{
    cap_mqtt_publish("lumilang/report", json, strlen(json), 0, true);
}

/* `line` and `col` say where a document broke; 0 leaves them out. */
static void refuse_at(const char *what, const char *why, size_t bytes, unsigned line, unsigned col)
{
    char json[128];
    int n = snprintf(json, sizeof(json),
                     "{\"t\":\"refused\",\"what\":\"%s\",\"why\":\"%s\",\"bytes\":%u",
                     what, why, (unsigned) bytes);
    if (line && n > 0 && (size_t) n < sizeof(json))
        n += snprintf(json + n, sizeof(json) - (size_t) n, ",\"line\":%u,\"col\":%u", line, col);
    if (n > 0 && (size_t) n < sizeof(json)) snprintf(json + n, sizeof(json) - (size_t) n, "}");
    report_json(json);
}

static void refuse(const char *what, const char *why, size_t bytes)
{
    refuse_at(what, why, bytes, 0, 0);
}

/* Swap `v` into a box slot, setting `*flag` with it; the old value back. */
static plug_doc_t *box_swap(plug_doc_t **slot, plug_doc_t *v, bool *flag, bool set)
{
    cap_control_critical_enter();
    plug_doc_t *old = *slot;
    *slot = v;
    if (flag) *flag = set;
    if (v || flag) s_box_fresh = true;
    cap_control_critical_exit();
    return old;
}

/* A document, or NULL for a cleared retain: the placeholder. */
static void took_doc(plug_doc_t *doc, size_t total)
{
    (void) total;
    plug_doc_free(box_swap(&s_box_doc, doc, &s_box_clear, doc == NULL));
}

/* A state replaces whatever waits in the box; a patch is folded into it, so
 * the UI task takes one document however many arrived. A patch that cannot
 * be folded is refused and what waited stays. Only this task fills the box. */
static void box_state(plug_doc_t *doc, bool patch, size_t total)
{
    bool whole = s_box_whole;
    plug_doc_t *held = box_swap(&s_box_state, NULL, NULL, false);
    if (patch && held) {
        plug_doc_err_t err;
        plug_doc_t *merged = plug_doc_merge(held, doc, !whole, &err);
        plug_doc_free(doc);
        if (merged) plug_doc_free(held);
        else refuse("patch", err.why, total);
        doc = merged ? merged : held;
        patch = !whole;
    } else {
        plug_doc_free(held);
    }
    box_swap(&s_box_state, doc, &s_box_whole, !patch);
}

/* A state or a patch; a cleared retain (NULL) is `{}`. */
static void took_state_or_patch(plug_doc_t *doc, bool patch, size_t total)
{
    plug_doc_err_t err;
    if (!doc && !(doc = plug_doc_merge(NULL, NULL, false, &err))) refuse(patch ? "patch" : "state", err.why, 0);
    else box_state(doc, patch, total);
}

static void took_state(plug_doc_t *doc, size_t total) { took_state_or_patch(doc, false, total); }
static void took_patch(plug_doc_t *doc, size_t total) { took_state_or_patch(doc, true, total); }

/* A message read from its pieces into `*r`, handed to `took` whole (NULL:
 * a cleared retain), or refused on the piece that broke it. @req CAP-6 */
static void on_pieces(plug_doc_reader_t **r, const char *what, void (*took)(plug_doc_t *, size_t),
                      const char *piece, size_t n, size_t off, size_t total)
{
    if (off == 0 && *r) {                          /* a new message: the last one broke off */
        plug_doc_free(plug_doc_read_end(*r, NULL));
        *r = NULL;
    }
    if (!piece) {
        plug_doc_free(plug_doc_read_end(*r, NULL));   /* NULL-safe: nothing half-built is kept */
        *r = NULL;
        refuse(what, "dropped", total);
        return;
    }
    if (off == 0 && total == 0) {
        took(NULL, 0);
        return;
    }
    if (off == 0 && !(*r = plug_doc_read_begin())) {
        refuse(what, "no_memory", total);
        return;
    }
    if (!*r) return;                               /* this message was already refused */
    if (plug_doc_read(*r, piece, n) && off + n != total) return;
    plug_doc_err_t err;
    plug_doc_t *doc = plug_doc_read_end(*r, &err);
    *r = NULL;
    if (doc) took(doc, total);
    else refuse_at(what, err.why, total, err.line, err.col);
}

static void on_doc(const char *leaf, const char *piece, size_t n, size_t off, size_t total)
{
    (void) leaf;
    on_pieces(&s_reader, "doc", took_doc, piece, n, off, total);
}

/* lumilang/state and lumilang/patch, each with its own reader. */
static void on_state(const char *leaf, const char *piece, size_t n, size_t off, size_t total)
{
    bool patch = !strcmp(leaf, "lumilang/patch");
    on_pieces(patch ? &s_patch_reader : &s_state_reader, patch ? "patch" : "state",
              patch ? took_patch : took_state, piece, n, off, total);
}

/* The UI task's side of the box. True when anything changed. */
static bool take_mail(void)
{
    if (!s_box_fresh) {
        return false;
    }
    cap_control_critical_enter();
    plug_doc_t *doc = s_box_doc;
    bool clear = s_box_clear;
    plug_doc_t *state = s_box_state;
    bool whole = s_box_whole;
    s_box_doc = NULL;
    s_box_state = NULL;
    s_box_clear = s_box_fresh = false;
    cap_control_critical_exit();
    if (doc || clear) {
        plug_doc_free(s_doc);
        s_doc = doc;
        s_server = s_doc != NULL;
        s_repaint = true;
        if (!s_doc) s_id[0] = '\0';   /* a cleared retain: back to the placeholder */
    }
    if (state && !whole) {                        /* patches: merged into the state here */
        plug_doc_err_t err;
        plug_doc_t *merged = plug_doc_merge(s_state, state, false, &err);
        plug_doc_free(state);
        state = merged;
        if (!merged) refuse("patch", err.why, 0);
    }
    if (state) {
        plug_doc_free(s_state);
        s_state = state;
    }
    return true;
}

/* The state a render gets: the server's, with `sys_link` over it, and the
 * device id while the placeholder shows. NULL when there is no room. */
static plug_doc_t *render_state(void)
{
    plug_doc_writer_t *w = plug_doc_write_begin();
    plug_doc_writef(w, "{\"sys_link\":\"%s\",", s_link ? "up" : "down");
    if (!s_server) plug_doc_writef(w, "\"sys_id\":\"%s\",", cap_mqtt_id());
    plug_doc_write(w, "}");
    plug_doc_t *sys = plug_doc_write_end(w, NULL);
    plug_doc_t *state = sys ? plug_doc_merge(s_state, sys, false, NULL) : NULL;
    plug_doc_free(sys);
    return state;
}

static void refresh(void)
{
    plug_doc_t *state = render_state();
    if (!state) {                 /* no room for it: the screen up stays, and the next tick tries */
        s_dirty = true;
        return;
    }
    s_refreshing = true;
    if (s_repaint) {
        plug_refresh_doc(state);
    } else {
        plug_patch_doc(state);
    }
    s_repaint = s_refreshing = false;
}

/* After a render of a new document: say what was built, or revert. */
static void report(void)
{
    const char *counts = "";
    esp_err_t err = plug_render_result(&counts);
    s_unreported = false;
    if (err != ESP_OK) {
        refuse("doc", "render", s_next_bytes);   /* the renderer put the last one back */
        s_server = s_id[0] != '\0';
        return;
    }
    memcpy(s_id, s_next_id, sizeof(s_id));
    char json[224];
    snprintf(json, sizeof(json), "{\"t\":\"built\",\"id\":\"%s\"%s%s}", s_id,
             counts[0] ? "," : "", counts);
    report_json(json);
}

/* Reopened after the server's document left the glass: nothing holds it any
 * more, so the broker's retained copy is asked for again. */
static void ask_again(void)
{
    s_server = false;
    s_id[0] = '\0';
    cap_mqtt_unsubscribe_pieces(on_doc);
    if (!cap_mqtt_subscribe_pieces("lumilang/doc", SIZE_MAX, on_doc)) {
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
    if (!s_doc) return wait_view;
    /* Handed over whole: the renderer keeps the tree, nothing here keeps text. */
    s_next_id[0] = '\0';
    plug_doc_name(s_doc, s_next_id, sizeof(s_next_id));
    s_next_bytes = plug_doc_bytes(s_doc);
    /* A swipe-strip pane asks too; only the glass's render has a result. */
    s_unreported = plug_active() && plug_active()->api == &lumilang_remote_api;
    plug_doc_t *doc = s_doc;
    s_doc = NULL;
    return plug_view_parsed(doc);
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

static void emit(const char *verb, const char *from, const char *value)
{
    char v[64], f[40], json[256];
    cap_control_json_safe(v, sizeof(v), verb);
    cap_control_json_safe(f, sizeof(f), from ? from : "");
    int n = snprintf(json, sizeof(json), "{\"doc\":\"%s\",\"v\":\"%s\"", s_id, v);
    if (value) n += snprintf(json + n, sizeof(json) - n, ",\"from\":\"%s\",\"value\":%s", f, value);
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
    emit(verb, NULL, NULL);
}

static void event_value(const char *verb, const char *from, double value)
{
    char num[24];
    snprintf(num, sizeof(num), "%.6g", value);
    emit(verb, from, num);
}

static esp_err_t init(void)
{
    bool ok = cap_mqtt_subscribe_pieces("lumilang/doc", SIZE_MAX, on_doc) &&
              cap_mqtt_subscribe_pieces("lumilang/state", SIZE_MAX, on_state) &&
              cap_mqtt_subscribe_pieces("lumilang/patch", SIZE_MAX, on_state);
    if (!ok) {
        cap_mqtt_unsubscribe_pieces(on_doc);
        cap_mqtt_unsubscribe_pieces(on_state);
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
