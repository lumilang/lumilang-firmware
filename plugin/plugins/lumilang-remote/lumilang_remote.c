/*
 * lumilang-remote - the panel renders a server's LumiLang document (#889).
 *
 *     dn/lumilang/doc    retained, replaces      up/lumilang/emit    every emit
 *     dn/lumilang/state  retained, replaces      up/lumilang/report  retained outcome
 *     dn/lumilang/patch  live top-level merge    up/lumilang/theme   retained, what it did
 *     dn/lumilang/theme  retained, the theme (SPEC 5)
 *
 * Each is parsed as its pieces arrive, no text held. @req CAP-6
 * mqtt-link's up/announce says `"remote":true` for a set with this (DEV-18).
 * Messages land on mqtt-link's task; the UI task takes them in view()/tick().
 */
/* @req PLG-94 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>

#include "cap_control.h"
#include "cap_https.h"
#include "cap_mqtt.h"
#include "esp_timer.h"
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
static plug_doc_t *s_box_theme;
static bool s_box_theme_set;        /* a theme arrived; NULL in the box is a cleared retain */
static volatile bool s_box_fresh;   /* read unlocked as a hint, then taken locked */

/* MQTT task only: what is being read from its pieces, a document, a state
 * and a patch - no copy of any text is made. @req CAP-6 */
static plug_doc_reader_t *s_reader, *s_state_reader, *s_patch_reader, *s_theme_reader;

/* UI task only. No copy of a document is kept once it has rendered: the
 * renderer's parsed tree is the copy, and DEV-9's revert comes from it.
 * @req CAP-5 */
static plug_doc_t *s_doc;  /* a document not yet handed to the renderer, or NULL */
static bool  s_server;     /* a server document is up, or on its way up */
static bool  s_repaint;    /* the next redraw needs view(), not only state */
static plug_doc_t *s_state;   /* the server's state, as the UI task has taken it */
static bool  s_link, s_unreported, s_refreshing, s_dirty;
static cap_mqtt_state_t s_conn;   /* where the link is, while the setup screen shows */
static const char *s_conn_why;
static unsigned s_dropped;
static char s_id[40];      /* the document on the glass, as emits name it */
static char s_next_id[40]; /* the document last handed over, until reported */
static size_t s_next_bytes;

/* A camera link, fetched on the worker and revalidated by ETag at a fixed pace
 * until our own measurements replace it. @req PLG-95 */
#define CAM_PACE_FULL_MS 4000
#define CAM_PACE_TILE_MS 15000
#define CAM_GAP_MS 800
#define CAM_NO_ROOM_MS 60000   /* a frame that did not fit is not asked for again sooner */
#define CAM_SLOTS 4

typedef struct {
    uint32_t slot;
    int64_t due_ms;
    char etag[72];
} cam_t;
static cam_t s_cam[CAM_SLOTS];   /* UI task */

/* The one fetch in flight, allocated at submit; the worker frees it. `lent`
 * is the frame on the glass, written in place when a second will not fit. */
typedef struct {
    uint32_t slot;
    cap_https_meta_t meta;
    char inm[72];
    uint8_t *buf, *lent;
    size_t len, lent_len;
    bool refused;
    char url[];
} cam_job_t;

/* What the job hands back; `buf` is the renderer's until put or abandoned. */
typedef struct {
    uint32_t slot;
    int status;
    esp_err_t err;
    uint8_t *buf, *lent;
    size_t len;
    int64_t expect;   /* Content-Length */
    bool refused;
    char etag[72];
} cam_done_t;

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

static void took_theme(plug_doc_t *doc, size_t total)
{
    (void) total;
    plug_doc_free(box_swap(&s_box_theme, doc, &s_box_theme_set, true));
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

static void on_theme(const char *leaf, const char *piece, size_t n, size_t off, size_t total)
{
    (void) leaf;
    on_pieces(&s_theme_reader, "theme", took_theme, piece, n, off, total);
}

/* The theme onto the glass, and what it did back to the server. @req UI-61 */
#define THEME_REPORT 1536
static void apply_theme(plug_doc_t *theme)
{
    char *json = plug_heap_room(THEME_REPORT) ? malloc(THEME_REPORT) : NULL;
    if (!json) {
        plug_doc_free(theme);
        refuse("theme", "no_memory", 0);
        return;
    }
    if (!plug_theme(theme, json, THEME_REPORT)) snprintf(json, THEME_REPORT, "{\"error\":\"no theme here\"}");
    cap_mqtt_publish("lumilang/theme", json, strlen(json), 0, true);
    free(json);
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
    plug_doc_t *state = s_box_state, *theme = s_box_theme;
    bool whole = s_box_whole, themed = s_box_theme_set;
    s_box_doc = s_box_state = s_box_theme = NULL;
    s_box_clear = s_box_theme_set = s_box_fresh = false;
    cap_control_critical_exit();
    if (themed) apply_theme(theme);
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

/* The setup screen's words for where the link is: an icon, a title, a line
 * under it. @req WEB-16 */
typedef struct {
    const char *icon, *title, *detail;
} setup_words_t;

static setup_words_t setup_words(cap_mqtt_state_t st)
{
    switch (st) {
    case CAP_MQTT_UNSET:
        return (setup_words_t){"mdi:alert-circle-outline", "Not set up yet",
                               "Install this panel from Home Assistant: open Displays, then Install a panel."};
    case CAP_MQTT_JOINING:
        return (setup_words_t){"mdi:wifi", "Joining Wi-Fi\u2026", ""};
    case CAP_MQTT_LOST:
        return (setup_words_t){"mdi:wifi-off", "No Wi-Fi", "The network is out of reach. Retrying\u2026"};
    case CAP_MQTT_REACHING:
        return (setup_words_t){"mdi:home-assistant", "Connecting to Home Assistant\u2026", ""};
    case CAP_MQTT_UP:
        return (setup_words_t){"mdi:check-network-outline", "Connected",
                               "Waiting for your screen from Home Assistant\u2026"};
    case CAP_MQTT_REFUSED:
        return (setup_words_t){"mdi:alert-circle", "Home Assistant refused this panel",
                               "In Home Assistant, open Displays and reinstall this panel."};
    default:
        return (setup_words_t){"mdi:alert-circle", "Can\u2019t reach Home Assistant",
                               "Restart the panel to try again."};
    }
}

/* The refusal or failure first, capitalised, then the words' own line. */
static void write_setup(plug_doc_writer_t *w)
{
    setup_words_t words = setup_words(s_conn);
    char why[48] = "";
    if (s_conn_why && s_conn_why[0]) {
        cap_control_json_safe(why, sizeof(why), s_conn_why);
        if (why[0] >= 'a' && why[0] <= 'z') why[0] = (char) (why[0] - 'a' + 'A');
    }
    plug_doc_writef(w, "\"sys_icon\":\"%s\",\"sys_title\":\"%s\",\"sys_detail\":\"%s%s%s\",\"sys_more\":%d,",
                    words.icon, words.title, why, why[0] && words.detail[0] ? ". " : "", words.detail,
                    why[0] || words.detail[0]);
}

/* The state a render gets: the server's, with `sys_link` over it, and the
 * device id and setup words while the placeholder shows. NULL when there is
 * no room. */
static plug_doc_t *render_state(void)
{
    plug_doc_writer_t *w = plug_doc_write_begin();
    plug_doc_writef(w, "{\"sys_link\":\"%s\",", s_link ? "up" : "down");
    if (!s_server) {
        plug_doc_writef(w, "\"sys_id\":\"%s\",", cap_mqtt_id());
        write_setup(w);
    }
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

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Pieces of a frame into the buffer, sized once from Content-Length. */
static bool cam_sink(const void *data, size_t n, void *ctx)
{
    cam_job_t *j = ctx;
    if (!j->buf) {
        int64_t len = j->meta.length;
        j->buf = len > 0 && (uint64_t) len <= SIZE_MAX ? plug_image_begin((size_t) len) : NULL;
        if (!j->buf && j->lent && (uint64_t) len == j->lent_len) j->buf = j->lent;
        if (!j->buf) {
            j->refused = true;
            return false;
        }
    }
    if (j->len + n > (size_t) j->meta.length) {
        j->refused = true;
        return false;
    }
    memcpy(j->buf + j->len, data, n);
    j->len += n;
    return true;
}

static void cam_fetch(void *arg)
{
    cam_job_t *j = arg;
    esp_err_t err = cap_https_get_stream_meta(j->url, &j->meta, cam_sink, j);
    cam_done_t done = { .slot = j->slot, .status = j->meta.status, .err = err, .buf = j->buf, .lent = j->lent,
                        .len = j->len, .expect = j->meta.length, .refused = j->refused };
    memcpy(done.etag, j->meta.etag, sizeof done.etag);
    if (!plug_publish(&done, sizeof done)) {
        plug_image_abandon(j->buf);
        if (j->lent != j->buf) plug_image_abandon(j->lent);
    }
    free(j);
}

static cam_t *cam_of(uint32_t slot, bool make)
{
    cam_t *free_one = NULL;
    for (size_t i = 0; i < CAM_SLOTS; i++) {
        if (s_cam[i].slot == slot) return &s_cam[i];
        if (!s_cam[i].slot && !free_one) free_one = &s_cam[i];
    }
    if (make && free_one) *free_one = (cam_t) { .slot = slot };
    return make ? free_one : NULL;
}

/* A fetch that came back: a whole 200 is drawn, a 304 costs nothing. */
/* A fetch that did not end in a whole frame: its buffers go back, a refusal is reported. */
static void cam_missed(const cam_done_t *d, cam_t *c, int64_t soonest)
{
    plug_image_abandon(d->buf);
    if (!d->refused) return;
    if (c) c->due_ms = soonest + CAM_NO_ROOM_MS;
    refuse("image", d->expect > 0 ? "no_room" : "no_length", d->expect > 0 ? (size_t) d->expect : 0);
}

static void cam_took(const cam_done_t *d)
{
    cam_t *c = cam_of(d->slot, false);
    int64_t soonest = now_ms() + CAM_GAP_MS;
    if (d->lent && d->lent != d->buf) plug_image_abandon(d->lent);   /* lent and not needed: given back */
    if (c && c->due_ms < soonest) c->due_ms = soonest;
    bool whole = d->err == ESP_OK && d->status == 200 && !d->refused && d->buf && (int64_t) d->len == d->expect;
    if (!whole || !c) {
        cam_missed(d, c, soonest);
        return;
    }
    if (plug_image_put(d->slot, d->buf, d->len)) memcpy(c->etag, d->etag, sizeof c->etag);
    else refuse("image", "header", d->len);
}

/* The next slot due, fetched on the worker; slots gone from the glass are forgotten. */
static void cam_tick(void)
{
    size_t n;
    const cam_done_t *d = plug_take(&n);
    if (d && n == sizeof *d) cam_took(d);
    bool seen[CAM_SLOTS] = { false };
    int64_t now = now_ms();
    plug_image_want_t w;
    for (size_t i = 0; plug_image_want(i, &w); i++) {
        cam_t *c = cam_of(w.slot, true);
        if (!c) continue;
        seen[c - s_cam] = true;
        if (now < c->due_ms || plug_working()) continue;
        size_t len = strlen(w.src) + 1;
        cam_job_t *j = plug_heap_room(sizeof *j + len) ? malloc(sizeof *j + len) : NULL;
        if (!j) continue;
        *j = (cam_job_t) { .slot = w.slot };
        j->lent = plug_image_lend(w.slot, &j->lent_len);
        memcpy(j->url, w.src, len);
        memcpy(j->inm, c->etag, sizeof j->inm);
        j->meta.if_none_match = j->inm[0] ? j->inm : NULL;
        if (plug_submit(cam_fetch, j)) {
            c->due_ms = now + (w.full ? CAM_PACE_FULL_MS : CAM_PACE_TILE_MS);
        } else {
            plug_image_abandon(j->lent);
            free(j);
        }
    }
    for (size_t i = 0; i < CAM_SLOTS; i++)
        if (!seen[i]) s_cam[i].slot = 0;
}

static void tick(void)
{
    bool link = cap_mqtt_connected();
    const char *why = s_conn_why;
    cap_mqtt_state_t conn = s_server ? s_conn : cap_mqtt_state(&why);   /* only while the setup screen shows */
    bool changed = take_mail() || link != s_link || s_dirty ||
                   (!s_server && (conn != s_conn || why != s_conn_why));
    s_link = link;
    s_conn = conn;
    s_conn_why = why;
    s_dirty = false;
    if (changed) {
        refresh();
    }
    if (s_unreported) {
        report();
    }
    cam_tick();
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
              cap_mqtt_subscribe_pieces("lumilang/patch", SIZE_MAX, on_state) &&
              cap_mqtt_subscribe_pieces("lumilang/theme", SIZE_MAX, on_theme);
    if (!ok) {
        cap_mqtt_unsubscribe_pieces(on_doc);
        cap_mqtt_unsubscribe_pieces(on_state);
        cap_mqtt_unsubscribe_pieces(on_theme);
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
