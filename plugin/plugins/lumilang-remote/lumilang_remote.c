/*
 * lumilang-remote - the panel renders a server's LumiLang document (#889).
 *
 *     dn/lumilang/doc    retained, replaces      up/lumilang/emit    every emit
 *     dn/lumilang/state  retained, replaces      up/lumilang/report  retained outcome
 *     dn/lumilang/patch  live top-level merge    up/lumilang/theme   retained, what it did
 *     dn/lumilang/state/<name>  retained, one source
 *     dn/lumilang/theme  retained, the theme (SPEC 5)
 *     dn/config/time  zone {"tz","posix"} retained; "utc" live (HA-40)
 *
 * Parsed as pieces arrive, no text held. @req CAP-6
 * mqtt-link's up/announce says `"remote":true` (DEV-18).
 * Messages land on mqtt-link's task; the UI task takes them in view()/tick().
 * Connected with no document: a local demo (PLG-106).
 */
/* @req PLG-94 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>

#include "cap_control.h"
#include "cap_https.h"
#include "cap_tcp.h"
#include "cap_time.h"
#include "cap_mqtt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "json_pick.h"
#include "plug.h"


extern const char wait_view[] asm("_binary_wait_lumi_json_start");
extern const char demo_view[] asm("_binary_demo_lumi_json_start");
extern const char demo_values[] asm("_binary_demo_state_json_start");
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
/* The document in the box was published live and differs from the last one
 * seen: it may ask for the front (PLG-94). `s_box_name` is its id. */
static volatile bool s_box_front;
static char s_box_name[40];

/* MQTT task only: what is being read from its pieces, a document, a state
 * and a patch - no copy of any text is made. @req CAP-6 */
static plug_doc_reader_t *s_reader, *s_state_reader, *s_patch_reader, *s_theme_reader, *s_source_reader;

/* Named state sources: dn/lumilang/state/<name>, each read as `<name>.<key>` over the state. @req PLG-151 */
#define SOURCE_LEAF "lumilang/state/"
#define SOURCES_MAX 8
#define SOURCE_NAME_MAX 16
#define SOURCE_BYTES_MAX 2048
#define SOURCE_REPLAY_US 3000000   /* a new session's retained sources have arrived by now */
_Static_assert(sizeof SOURCE_LEAF + SOURCE_NAME_MAX <= CAP_MQTT_LEAF_MAX, "a source's name reaches us whole");

typedef struct {
    char name[SOURCE_NAME_MAX + 1];   /* "" is a free slot; written under the critical section */
    bool fresh, stale;                /* `box` holds news (NULL: removed); not sent again since the link dropped */
    bool gone;                        /* removed since the UI task last looked, whatever came after */
    bool left_out;                    /* UI task: `held` no longer fits beside the plain state */
    plug_doc_t *box;                  /* handed over under the critical section */
    plug_doc_t *next, *held;          /* UI task: a message not yet tried, and the values that last fitted */
    uint64_t hash;                    /* FNV-1a 64 of the name and bytes, for a sleeper's record @req PWR-2 */
} source_t;
static source_t *s_sources;           /* SOURCES_MAX of them, from the first source on */
static const char *s_source_leaf;     /* MQTT task: the source being read */
static uint64_t s_source_run;
static bool s_source_link;            /* UI task: the link as the sources last saw it */
static int64_t s_source_back_us;      /* when it came back; 0 once the stale sources are gone */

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
/* Home Assistant has sent this panel something since boot, so it has added it; set on the MQTT task. @req PLG-106 */
static volatile bool s_heard;
static bool s_known;       /* s_heard as the UI task last drew it */
static bool s_net;         /* a network address, as the setup screen last said it */
static bool s_demo;        /* the placeholder is the demo, not the bare setup screen */
static char s_id[40];      /* the document on the glass, as emits name it */
static char s_next_id[40]; /* the document last handed over, until reported */
static size_t s_next_bytes;

/* A camera link, fetched on the worker and revalidated by ETag: the next frame is asked for once the last is drawn,
 * no sooner than the server's Retry-After, one fetch at a time. A link with `stand=N` names a live picture: one not
 * confirmed (a new frame or a 304) for N seconds leaves the glass. @req PLG-95 */
#define CAMERA_NO_ROOM_MS 60000   /* a frame that did not fit is not asked for again sooner; the most a failure waits */
#define CAMERA_RETRY_MS 500       /* the first wait after an answer with no new frame and no Retry-After; it doubles */
#define CAM_CHANGE_GAP_MS 200  /* a slot whose link changed (a new view) is fetched this soon after its last fetch */
#define CAM_REPORT_MS 10000    /* link changes the gap folded into one fetch are reported this often */
#define CAM_SLOTS 4
#define CAMERA_SIDE_MAX 2048   /* the server's bounds on an asked box: each side, and the pixels in all */
#define CAMERA_AREA_MAX (1024u * 1024u)
_Static_assert((CAMERA_SIDE_MAX / 2) * (CAMERA_SIDE_MAX / 2) <= CAMERA_AREA_MAX,
               "camera_url() halves an oversized box once");
/* The frame format asked for: raw (one LVGL RGB565 binary) until cam_fetch decodes jpeg, then jpeg only where
 * CONFIG_SOC_JPEG_DECODE_SUPPORTED (image_decode's codec). */
#define CAMERA_FORMAT "raw"
#define CAMERA_QUERY_ROOM sizeof "?w=2048&h=2048&fmt=" CAMERA_FORMAT
#define CAMERA_HEADER 12       /* an LVGL v9 image header, ahead of a raw frame's RGB565 pixels */

typedef struct {
    uint32_t slot;
    int64_t due_ms, done_ms;
    uint32_t wait_ms;   /* the wait after the last answer that brought no frame and named no Retry-After */
    uint32_t src;   /* a hash of the link last seen; 0 before the first */
    uint32_t box;   /* the drawn box last seen, width << 16 | height; its ETag names a frame of this size */
    bool changed;   /* the link or the box changed since the last fetch was submitted */
    uint32_t expires_s;   /* when the frame on the glass must go unless confirmed again, seconds up; 0: never */
    uint32_t barred;   /* the hash of the link last refused for its address or its query, reported once */
    char etag[72];
} cam_t;
static cam_t s_cam[CAM_SLOTS];   /* UI task */
static struct {
    unsigned folded;     /* link changes since the last report that waited for an earlier fetch */
    unsigned barred;     /* fetches refused for their address or their query, since boot */
    int64_t report_ms;
    bool over;           /* more linked images on the glass than CAM_SLOTS, reported once */
} s_cam_log;

/* The one fetch in flight, allocated at submit; the worker frees it. `lent`
 * is the frame on the glass, written in place when a second will not fit. */
typedef struct {
    uint32_t slot, box, src, expires_s;   /* `src` the link asked, hashed; the frame it confirms stands until then */
    cap_https_meta_t meta;
    char inm[72];
    uint8_t *buf, *lent;
    size_t len, lent_len;
    bool refused;
    char url[];
} cam_job_t;

/* What the job hands back; `buf` is the renderer's until put or abandoned. */
typedef struct {
    uint32_t slot, box, src, expires_s;
    int status;
    esp_err_t err;
    uint8_t *buf, *lent;
    size_t len;
    int64_t expect;   /* Content-Length */
    int32_t retry_after;   /* seconds, -1 when the answer named none */
    bool refused;
    const char *barred;   /* why the link's address is refused (link_address()), NULL when it is not */
    char etag[72];
} cam_done_t;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static uint32_t cam_hash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t) *s++) * 16777619u;
    return h ? h : 1;
}

#define STAND_MAX_S 86400

/* The seconds a link's `stand=N` names, a day at most so no expiry wraps; 0 for a link without it, a picture meant to
 * stay. */
static uint32_t link_stand(const char *src)
{
    const char *p = strstr(src, "stand=");
    unsigned long stand = p && p > src && (p[-1] == '?' || p[-1] == '&') ? strtoul(p + 6, NULL, 10) : 0;
    return stand < STAND_MAX_S ? (uint32_t) stand : STAND_MAX_S;
}

/* `<key>.secondsSinceUpdate`, the panel's own state key: whole seconds since the live picture whose link `<key>` holds
 * last brought a frame or a 304, -1 before the first. Kept only for the keys the document reads. While no picture of
 * such a link is fetched (hidden, another page), the panel asks the link itself at SINCE_BOX, no sooner than
 * SINCE_CHECK_MS after the last answer, so the age stays true and draws nothing. @req PLG-95 */
#define SINCE_SUFFIX ".secondsSinceUpdate"
#define SINCE_NAMES_MAX 8
#define SINCE_NAME_MAX 32
#define SINCE_LINK_MAX 512
#define SINCE_CHECK_MS 5000
#define SINCE_BOX 16              /* the side of the frame a check asks for, and drops */
#define SINCE_SLOT 0x80000000u    /* a check's slot, over its link's hash; the renderer's ids count up from 1 */
typedef struct {
    char name[SINCE_NAME_MAX + 1];
    char *link;     /* the live link `name` holds now, NULL when it holds none */
    uint32_t seen_after_boot;  /* when it was last confirmed, seconds up plus 1; 0: never */
    int32_t shown;  /* what the last render was given */
    cam_t camera;   /* the checks of it */
} since_t;
static since_t *s_since;   /* UI task, as is all of this; NULL while the document reads none */
static size_t s_since_count;

typedef struct {
    char word[SINCE_NAME_MAX + sizeof SINCE_SUFFIX];
    size_t length;   /* sizeof word: too long to be one of ours */
    bool escaped;
    char names[SINCE_NAMES_MAX][SINCE_NAME_MAX + 1];
    size_t count;
} since_scan_t;

static int32_t since_age(const since_t *since)
{
    return since->seen_after_boot ? (int32_t) ((uint32_t) (now_ms() / 1000) + 1u - since->seen_after_boot) : -1;
}

static void since_word(since_scan_t *scan)
{
    size_t tail = sizeof SINCE_SUFFIX - 1, length = scan->length;
    scan->length = 0;
    if (length <= tail || length >= sizeof scan->word || scan->word[0] == '.' ||
        memcmp(scan->word + length - tail, SINCE_SUFFIX, tail)) return;
    length -= tail;
    scan->word[length] = '\0';
    for (size_t i = 0; i < scan->count; i++)
        if (!strcmp(scan->names[i], scan->word)) return;
    if (scan->count < SINCE_NAMES_MAX) memcpy(scan->names[scan->count++], scan->word, length + 1);
}

static bool since_scan(void *context, const char *piece, size_t length)
{
    since_scan_t *scan = context;
    for (size_t i = 0; i < length; i++) {
        char c = piece[i];
        bool part = !scan->escaped && (c == '_' || c == '.' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                                       (c >= 'A' && c <= 'Z'));
        scan->escaped = !scan->escaped && c == '\\';
        if (!part) since_word(scan);
        else if (scan->length < sizeof scan->word) scan->word[scan->length++] = c;
    }
    return true;
}

/* The keys `document` reads; none for NULL, or with no memory to look. A key read before keeps what was seen. */
static void since_read(const plug_doc_t *document)
{
    since_scan_t *scan = document ? calloc(1, sizeof *scan) : NULL;
    if (scan) plug_doc_json(document, since_scan, scan);
    size_t count = scan ? scan->count : 0;
    since_t *next = count ? calloc(count, sizeof *next) : NULL;
    if (!next) count = 0;
    for (size_t i = 0; i < count; i++) {
        memcpy(next[i].name, scan->names[i], sizeof next[i].name);
        next[i].shown = -1;
        for (size_t old = 0; old < s_since_count; old++) {
            if (strcmp(s_since[old].name, next[i].name)) continue;
            next[i] = s_since[old];
            s_since[old].link = NULL;
        }
    }
    for (size_t old = 0; old < s_since_count; old++) free(s_since[old].link);
    free(s_since);
    free(scan);
    s_since = next;
    s_since_count = count;
}

/* A frame or a 304 for the link hashed `link`. */
static void since_confirm(uint32_t link)
{
    for (size_t i = 0; i < s_since_count; i++)
        if (s_since[i].link && cam_hash(s_since[i].link) == link)
            s_since[i].seen_after_boot = (uint32_t) (now_ms() / 1000) + 1u;
}

static cam_t *cam_of(uint32_t slot, bool make);

/* What a fetch's result belongs to: a picture's slot or a key's checks; NULL when it has gone. */
static cam_t *since_camera(uint32_t slot)
{
    if (!(slot & SINCE_SLOT)) return cam_of(slot, false);
    for (size_t i = 0; i < s_since_count; i++)   /* the first key holding the link: the one since_next() asks for */
        if (s_since[i].link && (SINCE_SLOT | cam_hash(s_since[i].link)) == slot) return &s_since[i].camera;
    return NULL;
}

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
    ESP_LOGW("lumilang-remote", "%s", json);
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

/* FNV-1a 64 over the pieces of the document and of the state being read, and of the last of each seen: no text is
 * held, only this. It is the hash Home Assistant puts in `dn/lumilang/rev`. MQTT task. @req PWR-2 */
#define FNV64_BASIS 14695981039346656037ULL
static uint64_t s_hash_run, s_hash_seen, s_state_run, s_state_seen;

static uint64_t fnv64(uint64_t hash, const char *piece, size_t length)
{
    for (size_t index = 0; piece && index < length; index++) hash = (hash ^ (uint8_t) piece[index]) * 1099511628211ULL;
    return hash;
}

/* The retained `dn/lumilang/rev`: its counter, and whether a sleeper's record already holds its hashes. MQTT task. */
static uint32_t s_rev_counter;
static uint64_t s_known_document, s_known_state;
typedef enum { REV_WAITING, REV_SAME, REV_DIFFERENT } rev_verdict_t;
static volatile rev_verdict_t s_rev_verdict;
static bool s_deferred;           /* UI task: the document and state are not subscribed yet; a woken sleeper asks `rev` first */
static int64_t s_deferred_since_us;
#define REV_WAIT_US 3000000       /* no `rev` this long after the link is up (an older server): fetch anyway */

static void follow_revision(void);

static bool s_note_due;   /* received, not yet drawn: the record must not vouch for it */

/* `~r`, first in a patch and in the state Home Assistant retains after it (HA-95). While every patch since the last
 * state read whole was one past the one before, a live state whose `~r` is the last patch's only repeats what the box
 * took: it is hashed for rev and not read. A replay (a retained delivery) is always read. MQTT task. @req HA-95 */
static uint32_t s_chain;       /* the `~r` the state has reached */
static bool s_chained;         /* s_chain holds: no patch broke off, was refused or skipped one since */
static uint32_t s_chain_next;  /* the message being read: the `~r` it reaches once taken; 0 breaks the chain */
static bool s_skipping;        /* the state being read repeats the patches taken: a sleeper only hashes its pieces */
static bool s_sleeper;         /* it sleeps, so rev's record needs the hash of every state; set at init */

/* Past JSON white space from `i`. */
static size_t past_space(const char *p, size_t n, size_t i)
{
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r')) i++;
    return i;
}

/* Past white space and then `text`: the index after it, or `n` when it is not there. */
static size_t past(const char *p, size_t n, size_t i, const char *text)
{
    size_t len = strlen(text);
    i = past_space(p, n, i);
    return n - i >= len && !memcmp(p + i, text, len) ? i + len : n;
}

/* `{"~r": 12, ...`: the revision a message opens with in its first piece, or 0. */
static uint32_t head_revision(const char *p, size_t n)
{
    size_t i = past_space(p, n, past(p, n, past(p, n, past(p, n, 0, "{"), "\"~r\""), ":")), start = i;
    uint64_t v = 0;
    while (i < n && i - start < 10 && p[i] >= '0' && p[i] <= '9') v = v * 10u + (uint64_t) (p[i++] - '0');
    bool ends = i < n && p[i] && strchr(",} \t\r\n", p[i]);
    return i > start && ends && v <= UINT32_MAX ? (uint32_t) v : 0;
}

/* What a sleeper's record carries of the sources: 0 with none. @req PWR-2 */
static uint64_t sources_hash(void)
{
    uint64_t hash = 0;
    for (int index = 0; s_sources && index < SOURCES_MAX; index++) hash ^= s_sources[index].hash;
    return hash;
}

/* What this wake drew, for the core to keep: both hashes and the counter. Only after the frame is built. @req PWR-2 */
static void note_revision(void)
{
    cap_control_critical_enter();   /* a hash is two loads on a 32-bit core, stored by the MQTT task under this lock */
    uint64_t document = s_hash_seen, state = s_state_seen, sources = sources_hash();
    s_note_due = false;
    cap_control_critical_exit();
    if (document && state) cap_control_rev_note(s_rev_counter, document, state ^ sources);
}

/* The id into `text`, JSON-safe; false when it does not fit, and `text` is then a cut prefix, never a name. No id is "" and fits. */
static bool doc_id(const plug_doc_t *doc, char *text, size_t room)
{
    text[0] = '\0';
    if (!plug_doc_name(doc, text, room) && text[0]) return false;
    cap_control_json_safe(text, room, text);
    return true;
}

/* A document, or NULL for a cleared retain: the placeholder. One that differs
 * from the last seen may ask for the front when it is live, or is the first
 * this boot took (a restart's replay); a reconnect's replay or the same bytes
 * again never does. @req PLG-94 */
static void took_doc(plug_doc_t *doc, size_t total)
{
    char name[sizeof s_box_name] = "";
    if (doc && !doc_id(doc, name, sizeof name)) {   /* never named by a cut of its id */
        plug_doc_free(doc);
        refuse("doc", "id_too_long", total);
        return;
    }
    bool fresh = doc && s_hash_run != s_hash_seen && (!cap_mqtt_retained() || !s_hash_seen);
    if (!fresh) name[0] = '\0';
    cap_control_critical_enter();
    plug_doc_t *old = s_box_doc;
    s_hash_seen = doc ? s_hash_run : 0;
    s_box_doc = doc;
    s_box_clear = doc == NULL;
    s_box_front = fresh;
    memcpy(s_box_name, name, sizeof name);
    s_box_fresh = true;
    s_note_due = s_note_due || doc != NULL;
    cap_control_critical_exit();
    plug_doc_free(old);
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
        if (merged) {
            plug_doc_free(held);
        } else {
            refuse("patch", err.why, total);
            s_chain_next = 0;
        }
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
    if (doc && !plug_doc_admit(doc)) {   /* older than a shared key this panel holds: a late copy (PRO-7) */
        plug_doc_free(doc);
        return;
    }
    if (!doc && !(doc = plug_doc_merge(NULL, NULL, false, &err))) refuse(patch ? "patch" : "state", err.why, 0);
    else {
        box_state(doc, patch, total);
        s_chain = s_chain_next;
        s_chained = s_chain_next != 0;
    }
}

static void took_theme(plug_doc_t *doc, size_t total)
{
    (void) total;
    plug_doc_free(box_swap(&s_box_theme, doc, &s_box_theme_set, true));
}

static void took_state(plug_doc_t *doc, size_t total)
{
    bool had = doc != NULL;
    took_state_or_patch(doc, false, total);
    if (had) {
        cap_control_critical_enter();
        s_state_seen = s_state_run;
        s_note_due = true;
        cap_control_critical_exit();
    }
}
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
    if (off == 0 && !(*r = took == took_doc ? plug_view_read_begin() : plug_doc_read_begin())) {   /* state never reads braces */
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
    s_heard = true;
    s_hash_run = fnv64(off == 0 ? FNV64_BASIS : s_hash_run, piece, n);
    on_pieces(&s_reader, "doc", took_doc, piece, n, off, total);
}

/* A live state that repeats the patches taken: its pieces hashed for rev, nothing read. @req HA-95 */
static void skip_state(const char *piece, size_t n, size_t off, size_t total)
{
    if (off == 0 && s_state_reader) {
        plug_doc_free(plug_doc_read_end(s_state_reader, NULL));
        s_state_reader = NULL;
    }
    if (!piece) {
        s_skipping = false;   /* cut off: the hash names nothing, and the state it repeats is held anyway */
        return;
    }
    if (off + n != total) return;
    s_skipping = false;
    cap_control_critical_enter();
    s_state_seen = s_sleeper ? s_state_run : 0;   /* a mains panel keeps no record: nothing to hash for */
    s_note_due = true;
    cap_control_critical_exit();
}

/* A state or a patch starts: a live state that repeats the chain is skipped; anything else breaks the chain until it is
 * taken, and a patch one past it, or a state, names where it goes on. */
static void chain_start(bool patch, const char *piece, size_t n)
{
    uint32_t head = head_revision(piece, n);
    bool chained = s_chained && head;
    s_skipping = !patch && chained && head == s_chain && !cap_mqtt_retained();
    if (patch) s_chain_next = chained && head == s_chain + 1u ? head : 0;
    else s_chain_next = head;
    if (!s_skipping) s_chained = false;
}

/* lumilang/state and lumilang/patch, each with its own reader. */
static void on_state(const char *leaf, const char *piece, size_t n, size_t off, size_t total)
{
    bool patch = !strcmp(leaf, "lumilang/patch");
    s_heard = true;
    if (off == 0 && piece) chain_start(patch, piece, n);
    if (!patch && (s_sleeper || !s_skipping)) s_state_run = fnv64(off == 0 ? FNV64_BASIS : s_state_run, piece, n);
    if (!patch && s_skipping) {
        skip_state(piece, n, off, total);
        return;
    }
    on_pieces(patch ? &s_patch_reader : &s_state_reader, patch ? "patch" : "state",
              patch ? took_patch : took_state, piece, n, off, total);
}

static void on_theme(const char *leaf, const char *piece, size_t n, size_t off, size_t total)
{
    (void) leaf;
    s_heard = true;
    on_pieces(&s_theme_reader, "theme", took_theme, piece, n, off, total);
}

/* A source refused, named as `state/<name>`. */
static void refuse_source(const char *leaf, const char *why, size_t bytes)
{
    char what[CAP_MQTT_LEAF_MAX];
    cap_control_json_safe(what, sizeof what, leaf + sizeof "lumilang/" - 1);
    refuse(what, why, bytes);
}

/* The slot holding `name`, else a free one when `make`; NULL for neither. Under the critical section. */
static source_t *source_slot(const char *name, bool make)
{
    source_t *spare = NULL;
    for (source_t *slot = s_sources; slot < s_sources + SOURCES_MAX; slot++) {
        if (!strcmp(slot->name, name)) return slot;
        if (!spare && !slot->name[0]) spare = slot;
    }
    return make ? spare : NULL;
}

/* `slot` hands `values` (NULL: the source goes) to the UI task; what it replaces, to free. Under the critical section. */
static plug_doc_t *source_put(source_t *slot, plug_doc_t *values, const char *name, uint64_t hash)
{
    plug_doc_t *replaced = slot->box;
    slot->box = values;
    slot->hash = values ? hash : 0;
    strcpy(slot->name, values ? name : "");
    slot->fresh = s_box_fresh = true;
    slot->gone = slot->gone || !values;
    slot->stale = false;
    return replaced;
}

/* A source's whole message, NULL for a cleared retain: it goes. MQTT task. @req PLG-151 */
static void took_source(plug_doc_t *doc, size_t total)
{
    const char *name = s_source_leaf + sizeof SOURCE_LEAF - 1;
    bool kept = doc != NULL;
    plug_doc_err_t refusal = { "no_memory", 0, 0 };
    plug_doc_t *values = NULL;
    if (doc) {
        values = plug_doc_prefixed(doc, name, &refusal);
        plug_doc_free(doc);
        if (values && !s_sources) s_sources = calloc(SOURCES_MAX, sizeof *s_sources);
        if (!values || !s_sources) {
            plug_doc_free(values);
            refuse_source(s_source_leaf, refusal.why, total);
            return;
        }
    }
    if (!s_sources) return;
    plug_doc_t *unused = values;
    cap_control_critical_enter();
    source_t *slot = source_slot(name, kept);
    if (slot) {
        unused = source_put(slot, values, name, s_source_run);
        s_note_due = s_note_due || s_sleeper;
    }
    cap_control_critical_exit();
    plug_doc_free(unused);
    if (!slot && kept) refuse_source(s_source_leaf, "too_many", total);
}

/* `[a-z][a-z0-9_]*`, at most SOURCE_NAME_MAX, and never `g`, the globals'. */
static bool source_name_ok(const char *name)
{
    size_t length = strlen(name);
    return name[0] >= 'a' && name[0] <= 'z' && length <= SOURCE_NAME_MAX && strcmp(name, "g") &&
           strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_") == length;
}

/* dn/lumilang/state/<name>: refused for its name or length, else read as a state is. MQTT task. @req PLG-151 */
static void on_source(const char *leaf, const char *piece, size_t length, size_t offset, size_t total)
{
    const char *name = leaf + sizeof SOURCE_LEAF - 1;
    const char *why = !source_name_ok(name) ? "name" : total > SOURCE_BYTES_MAX ? "too_large" : NULL;
    if (why) {
        if (!offset) refuse_source(leaf, why, total);
        return;
    }
    s_source_leaf = leaf;
    s_source_run = fnv64(offset == 0 ? fnv64(FNV64_BASIS, name, strlen(name)) : s_source_run, piece, length);
    on_pieces(&s_source_reader, leaf + sizeof "lumilang/" - 1, took_source, piece, length, offset, total);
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

/* A patch the UI task could not merge left the state behind it, and the state after it may have been skipped: the
 * broker's retained copy is asked for again, and a replay is read whole. @req HA-95 */
static void ask_state_again(void)
{
    cap_mqtt_unsubscribe_pieces(on_state);
    if (!cap_mqtt_subscribe_pieces("lumilang/state", SIZE_MAX, on_state) ||
        !cap_mqtt_subscribe_pieces("lumilang/patch", SIZE_MAX, on_state)) {
        refuse("state", "resubscribe", 0);
    }
}

/* A state, or patches to merge into the one held: kept only when the result fits one state's size. UI task. */
static void hold_state(plug_doc_t *state, bool whole)
{
    plug_doc_err_t error = { 0 };
    if (!whole) {                             /* patches: merged into the state here */
        plug_doc_t *merged = plug_doc_merge(s_state, state, false, &error);
        plug_doc_free(state);
        state = merged;
    }
    if (state && plug_doc_state_fits(state)) {
        plug_doc_free(s_state);
        s_state = state;
    } else {                                  /* the last one that fitted stays; the next is read, chained or not */
        if (state) error.why = "too_large";      /* a merge that failed has said why itself */
        plug_doc_free(state);
        refuse(whole ? "state" : "patch", error.why, 0);
        s_chained = false;
        if (!whole) ask_state_again();
    }
}

/* Each source's news out of the box: a new message waits for the next render to try it. UI task. */
static void take_sources(void)
{
    for (int index = 0; s_sources && index < SOURCES_MAX; index++) {
        source_t *slot = &s_sources[index];
        cap_control_critical_enter();
        bool fresh = slot->fresh, gone = slot->gone;
        plug_doc_t *values = slot->box;
        slot->box = NULL;
        slot->fresh = slot->gone = false;
        cap_control_critical_exit();
        if (gone) {
            plug_doc_free(slot->held);
            slot->held = NULL;
            slot->left_out = false;
        }
        if (fresh) {
            plug_doc_free(slot->next);
            slot->next = values;
        }
    }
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
    s_box_clear = s_box_theme_set = s_box_fresh = s_box_front = false;
    cap_control_critical_exit();
    take_sources();
    if (themed) apply_theme(theme);
    if (doc || clear) {
        plug_doc_free(s_doc);
        s_doc = doc;
        s_server = s_doc != NULL;
        s_repaint = true;
        since_read(s_doc);
        if (!s_doc) s_id[0] = '\0';   /* a cleared retain: back to the placeholder */
    }
    if (state) hold_state(state, whole);
    return true;
}

/* A removal sent while the panel was away never arrives (a clean session), so a source the new session's retained
 * messages have not named again goes. UI task. @req PLG-151 */
static void follow_sources(void)
{
    bool link = cap_mqtt_connected();
    if (!s_sources) return;
    if (link != s_source_link) {
        s_source_link = link;
        s_source_back_us = link ? esp_timer_get_time() : 0;
        for (int index = 0; !link && index < SOURCES_MAX; index++) s_sources[index].stale = true;
        return;
    }
    if (!s_source_back_us || esp_timer_get_time() - s_source_back_us <= SOURCE_REPLAY_US) return;
    s_source_back_us = 0;
    for (int index = 0; index < SOURCES_MAX; index++) {
        source_t *slot = &s_sources[index];
        cap_control_critical_enter();
        plug_doc_t *unused = slot->stale && slot->name[0] ? source_put(slot, NULL, NULL, 0) : NULL;
        cap_control_critical_exit();
        plug_doc_free(unused);
    }
}

/* The setup screen's words for where the link is: an icon, a title, a line
 * under it. @req WEB-16 */
typedef struct {
    const char *icon, *title, *detail;
} setup_words_t;

/* The verb of the setup screen's Pair key: the core's setup screen opens, which finds Home Assistant and shows the code.
 * Its own, because a plugin's screen may not send a `sys.` verb (SEC-20). @req PROV-2 */
#define VERB_PAIR "remote.pair"

/* No server kept: the way to one is the panel's own pairing, which needs a network first. @req PROV-2 @req WEB-16 */
static setup_words_t unset_words(void)
{
    if (!s_net) {
        return (setup_words_t){"mdi:wifi", "Waiting for Wi-Fi",   /* also the first seconds of a boot: no address yet */
                               "To choose a network, open Settings: swipe down from the top edge."};
    }
    if (!cap_mqtt_join_open()) {
        return (setup_words_t){"mdi:home-assistant", "Not paired yet", "Restart the panel to pair it with Home Assistant."};
    }
    return (setup_words_t){"mdi:home-assistant", "Not paired yet",
                           "Tap Pair for a code, then enter it in Home Assistant under Displays, Panels."};
}

static setup_words_t setup_words(cap_mqtt_state_t st)
{
    switch (st) {
    case CAP_MQTT_UNSET:
        return unset_words();
    case CAP_MQTT_JOINING:
        return (setup_words_t){"mdi:wifi", "Joining Wi-Fi\u2026", ""};
    case CAP_MQTT_LOST:
        return (setup_words_t){"mdi:wifi-off", "No Wi-Fi", "The network is out of reach. Retrying\u2026"};
    case CAP_MQTT_REACHING:
        return (setup_words_t){"mdi:home-assistant", "Connecting to Home Assistant\u2026", ""};
    case CAP_MQTT_UP:
        if (!s_known) {
            return (setup_words_t){"mdi:home-assistant", "Waiting for approval",
                                   "In Home Assistant, open Settings > Devices & services and add this panel."};
        }
        return (setup_words_t){"mdi:check-network-outline", "Nothing to show yet",
                               "Connected. In Home Assistant, open Displays and give this panel a screen."};
    case CAP_MQTT_REFUSED:
        return (setup_words_t){"mdi:alert-circle",
                               s_conn_why && strstr(s_conn_why, "certificate") ? "The connection is not trusted" : "Home Assistant refused this panel",
                               cap_mqtt_forgettable() ? "In Settings, tap Forget server, then pair again."   /* @req SEC-40 */
                                                      : "In Home Assistant, open Displays and reinstall this panel."};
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
    plug_doc_writef(w, "\"sys_icon\":\"%s\",\"sys_title\":\"%s\",\"sys_detail\":\"%s%s%s\",\"sys_more\":%d,\"sys_pair\":%d,",
                    words.icon, words.title, why, why[0] && words.detail[0] ? ". " : "", words.detail,
                    why[0] || words.detail[0], s_conn == CAP_MQTT_UNSET && s_net && cap_mqtt_join_open());
}

/* The demo's sample values, parsed again for each render; NULL when there is no room. */
static plug_doc_t *demo_state(void)
{
    plug_doc_reader_t *reader = plug_doc_read_begin();
    if (reader) plug_doc_read(reader, demo_values, strlen(demo_values));
    return plug_doc_read_end(reader, NULL);
}

/* `values` over `*state`; false, `*state` as it was, when the two do not fit one state. A `*state` left NULL says there
 * was no memory to find out. */
static bool add_values(plug_doc_t **state, const plug_doc_t *values)
{
    plug_doc_err_t error;
    plug_doc_t *merged = plug_doc_merge(*state, values, false, &error);
    if (merged ? !plug_doc_state_fits(merged) : strcmp(error.why, "no_memory") != 0) {
        plug_doc_free(merged);
        return false;
    }
    plug_doc_free(*state);
    *state = merged;
    return true;
}

/* `slot`'s new message or held values not shown, reported as `state/<name>`. UI task. */
static void refuse_slot(const source_t *slot, const char *why, size_t bytes)
{
    char leaf[sizeof SOURCE_LEAF + SOURCE_NAME_MAX] = SOURCE_LEAF;
    cap_control_critical_enter();
    memcpy(leaf + sizeof SOURCE_LEAF - 1, slot->name, sizeof slot->name);
    cap_control_critical_exit();
    refuse_source(leaf, why, bytes);
}

/* Each named source's values over `state`, which is consumed; NULL when there is no memory. The whole stays within one
 * state's size: shown sources go first, then new messages, then those left out, so one cannot displace another. A message
 * that does not fit is refused and its source keeps what it had; values the plain state has grown past are left out
 * until they fit. @req PLG-151 */
static plug_doc_t *with_sources(plug_doc_t *state)
{
    for (int turn = 0; s_sources && turn < 4; turn++) {
        for (source_t *slot = s_sources; state && slot < s_sources + SOURCES_MAX; slot++) {
            if (turn != 2 * slot->left_out + (slot->next != NULL)) continue;
            if (slot->next) {
                if (add_values(&state, slot->next)) {
                    if (!state) break;
                    plug_doc_free(slot->held);
                    slot->held = slot->next;
                    slot->next = NULL;
                    slot->left_out = false;
                    continue;
                }
                refuse_slot(slot, "too_large", plug_doc_bytes(slot->next));
                plug_doc_free(slot->next);
                slot->next = NULL;
            }
            if (slot->held) {
                bool fits = add_values(&state, slot->held);
                if (!state) break;
                if (!fits && !slot->left_out) refuse_slot(slot, "left_out", plug_doc_bytes(slot->held));
                slot->left_out = !fits;
            }
        }
    }
    return state;
}

/* The state a render gets: the server's or the demo's, `sys_link` and the named sources over it, the setup words while
 * the placeholder shows; NULL when there is no room. A moved `page` sends the demo back to its status page (UI-57's give-way). */
static plug_doc_t *render_state(void)
{
    plug_doc_writer_t *w = plug_doc_write_begin();
    plug_doc_writef(w, "{\"sys_link\":\"%s\",", s_link ? "up" : "down");
    if (!s_server) {
        plug_doc_writef(w, "\"sys_id\":\"%s\",", cap_mqtt_id());
        write_setup(w);
    }
    if (s_demo) plug_doc_writef(w, "\"page\":%d,", s_known ? -1 : 0);
    plug_doc_write(w, "}");
    plug_doc_t *sys = plug_doc_write_end(w, NULL);
    plug_doc_t *under = s_demo ? demo_state() : s_state;
    plug_doc_t *state = sys && (under || !s_demo) ? plug_doc_merge(under, sys, false, NULL) : NULL;
    if (state && !plug_doc_state_fits(state)) {   /* a state at the limit goes without the panel's own keys */
        plug_doc_free(state);
        state = plug_doc_merge(under, NULL, false, NULL);
    }
    plug_doc_free(sys);
    if (s_demo) plug_doc_free(under);
    return with_sources(state);
}

static bool since_feed(void *context, const char *piece, size_t length)
{
    return json_pick_feed(context, piece, length);
}

/* A key that takes a link another holds: the age is the link's, and it is asked for soon. */
static void since_share(since_t *since)
{
    if (!since->link) return;
    for (size_t i = 0; i < s_since_count; i++)
        if (&s_since[i] != since && s_since[i].link && !strcmp(s_since[i].link, since->link) &&
            s_since[i].seen_after_boot > since->seen_after_boot) since->seen_after_boot = s_since[i].seen_after_boot;
    since_camera(SINCE_SLOT | cam_hash(since->link))->due_ms = 0;
}

/* The live link `state` holds under `since`'s key, noted: none for a text too long for one. */
static void since_note(since_t *since, const plug_doc_t *state)
{
    char path[SINCE_NAME_MAX + 2];
    snprintf(path, sizeof path, "/%s", since->name);
    const char *paths[1] = { path };
    json_pick_t *pick = json_pick_open(paths, 1, SINCE_LINK_MAX);
    bool read = pick && plug_doc_json(state, since_feed, pick) && json_pick_end(pick);
    const char *link = read ? json_pick_first(pick, 0, JSON_STREAM_STRING) : NULL;
    if (link && !link_stand(link)) link = NULL;
    if (read && (!link || !since->link || strcmp(link, since->link))) {
        free(since->link);
        since->link = link ? malloc(strlen(link) + 1) : NULL;
        if (since->link) strcpy(since->link, link);
        since->camera.due_ms = 0;
        since_share(since);
    }
    json_pick_close(pick);
}

/* `state` with each read key's age over it, the links it holds noted; NULL when there is no memory. */
static plug_doc_t *with_since(plug_doc_t *state)
{
    plug_doc_writer_t *w = plug_doc_write_begin();
    plug_doc_write(w, "{");
    for (size_t i = 0; i < s_since_count; i++) {
        since_t *since = &s_since[i];
        since_note(since, state);
        since->shown = since_age(since);
        plug_doc_writef(w, "\"%s" SINCE_SUFFIX "\":%d,", since->name, (int) since->shown);
    }
    plug_doc_write(w, "}");
    plug_doc_t *ages = plug_doc_write_end(w, NULL);
    if (ages) add_values(&state, ages);
    plug_doc_free(ages);
    return state;
}

/* A read key's age that the screen does not show yet asks for a repaint. */
static void since_follow(void)
{
    for (size_t i = 0; s_server && i < s_since_count; i++)
        if (since_age(&s_since[i]) != s_since[i].shown) s_dirty = true;
}

static void refresh(void)
{
    plug_doc_t *state = render_state();
    if (state && s_server && s_since_count) state = with_since(state);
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
        s_note_due = false;
        char refusal[256];   /* counts is at most 127 bytes */
        snprintf(refusal, sizeof(refusal),
                 "{\"t\":\"refused\",\"what\":\"doc\",\"why\":\"render\",\"bytes\":%u,\"err\":\"%s\"%s%s}",
                 (unsigned) s_next_bytes, esp_err_to_name(err), counts[0] ? "," : "", counts);
        report_json(refusal);   /* the renderer put the last one back */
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

/* Until the first other view this boot, joining the network or reaching the server keeps the panel's boot screen:
 * nothing there for a person to act on. Live, since the first view comes before a tick. @req UI-210 */
static bool booting(void)
{
    static bool shown_other;
    cap_mqtt_state_t link = cap_mqtt_state(NULL);
    shown_other = shown_other || plug_boot_ended() || s_doc || (link != CAP_MQTT_JOINING && link != CAP_MQTT_REACHING);   /* s_doc: it came before the link dropped */
    return !shown_other;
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
    if (booting()) return plug_view_boot;
    if (!s_doc) return s_demo ? demo_view : wait_view;
    /* Handed over whole: the renderer keeps the tree, nothing here keeps text. */
    (void) doc_id(s_doc, s_next_id, sizeof(s_next_id));   /* took_doc refused one that does not fit */
    s_next_bytes = plug_doc_bytes(s_doc);
    /* A swipe-strip pane asks too; only the glass's render has a result. */
    s_unreported = plug_active() && plug_active()->api == &lumilang_remote_api;
    plug_doc_t *doc = s_doc;
    s_doc = NULL;
    return plug_view_parsed(doc);
}

/* Pieces of a frame into the buffer, sized once from Content-Length. */
static bool cam_sink(const void *data, size_t n, void *ctx)
{
    cam_job_t *j = ctx;
    if (!j->buf) {
        int64_t len = j->meta.length;
        j->buf = len > 0 && (uint64_t) len <= SIZE_MAX ? plug_image_begin((size_t) len) : NULL;
        if (!j->buf && j->lent && len > 0 && (uint64_t) len <= j->lent_len) j->buf = j->lent;   /* a smaller frame too */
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

/* An IPv4 address a document's link may not reach: this network (0/8), loopback (127/8), link-local (169.254/16, the
 * cloud metadata address among them), multicast, reserved and broadcast (224/3). */
static bool v4_barred(const uint8_t a[4])
{
    return a[0] == 0 || a[0] == 127 || (a[0] == 169 && a[1] == 254) || a[0] >= 224;
}

/* `text` as a dotted quad into `a`; false when it is not one. */
static bool v4_of(const char *text, uint8_t a[4])
{
    unsigned v[4];
    char end;
    if (sscanf(text, "%3u.%3u.%3u.%3u%c", &v[0], &v[1], &v[2], &v[3], &end) != 4) return false;
    for (int i = 0; i < 4; i++) {
        if (v[i] > 255) return false;
        a[i] = (uint8_t) v[i];
    }
    return true;
}

/* One side of an IPv6 address's `::`: hex groups, the last of them maybe a dotted IPv4 tail, into `g`; how many, or -1. */
static int v6_side(const char *p, const char *end, uint16_t g[8])
{
    int n = 0;
    while (p < end) {
        uint8_t v4[4];
        char tail[16];
        size_t left = (size_t) (end - p);
        if (memchr(p, '.', left) && left < sizeof tail) {   /* ::ffff:127.0.0.1 */
            memcpy(tail, p, left);
            tail[left] = '\0';
            if (n > 6 || !v4_of(tail, v4)) return -1;
            g[n++] = (uint16_t) (v4[0] << 8 | v4[1]);
            g[n++] = (uint16_t) (v4[2] << 8 | v4[3]);
            return n;
        }
        char *stop;
        unsigned long v = strtoul(p, &stop, 16);
        if (stop == p || stop - p > 4 || stop > end || n == 8) return -1;
        g[n++] = (uint16_t) v;
        p = stop;
        if (p < end && *p++ != ':') return -1;
    }
    return n;
}

/* An IPv6 address as written between a link's brackets, into `a`; false when it is not one. */
static bool v6_of(const char *text, uint8_t a[16])
{
    uint16_t head[8], tail[8], g[8] = { 0 };
    const char *gap = strstr(text, "::"), *end = text + strlen(text);
    int nh = v6_side(text, gap ? gap : end, head), nt = gap ? v6_side(gap + 2, end, tail) : 0;
    if (nh < 0 || nt < 0 || nh + nt > 8 || (!gap && nh != 8)) return false;
    memcpy(g, head, (size_t) nh * sizeof *g);
    memcpy(g + 8 - nt, tail, (size_t) nt * sizeof *g);
    for (int i = 0; i < 8; i++) {
        a[2 * i] = (uint8_t) (g[i] >> 8);
        a[2 * i + 1] = (uint8_t) g[i];
    }
    return true;
}

/* Unspecified, loopback, link-local (fe80::/10), multicast (ff00::/8), or an IPv4 one barred above, mapped or
 * compatible. */
static bool v6_barred(const uint8_t a[16])
{
    static const uint8_t zero[10] = {0};
    if (a[0] == 0xFF || (a[0] == 0xFE && (a[1] & 0xC0) == 0x80)) return true;
    bool v4ish = !memcmp(a, zero, 10) && ((a[10] == 0xFF && a[11] == 0xFF) || (a[10] == 0 && a[11] == 0));
    return v4ish && v4_barred(a + 12);
}

/* The IPv4 address `url` is fetched from, resolved once, into `address` ("" for a bracketed IPv6 literal); `*barred`
 * names why it may not be fetched (its host is, or resolves to, an address barred above), else NULL. A private LAN
 * address is allowed - Home Assistant's camera links are on one. Worker: it may wait on DNS. @req SEC-23 */
static esp_err_t link_address(const char *url, char address[16], const char **barred)
{
    address[0] = '\0';
    *barred = "host";
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t n = strcspn(p, "/?#");
    const char *at = memchr(p, '@', n);   /* user:pass@ is not the host */
    if (at) { n -= (size_t) (at + 1 - p); p = at + 1; }
    char host[64];
    if (n == 0 || n >= sizeof host) return ESP_OK;
    memcpy(host, p, n);
    host[n] = '\0';
    if (host[0] == '[') {
        char *close = strchr(host, ']');
        uint8_t a[16];
        if (close) *close = '\0';
        *barred = !close || !v6_of(host + 1, a) ? "host" : v6_barred(a) ? "address" : NULL;
        return ESP_OK;
    }
    char *colon = strchr(host, ':');
    if (colon) *colon = '\0';
    uint8_t a[4];
    *barred = NULL;
    esp_err_t resolved = cap_tcp_resolve(host, address, 16);
    if (resolved == ESP_OK && (!v4_of(address, a) || v4_barred(a))) *barred = "address";
    return resolved;
}

static void cam_fetch(void *arg)
{
    cam_job_t *j = arg;
    char address[16];
    const char *barred;
    esp_err_t outcome = link_address(j->url, address, &barred);
    j->meta.address = address[0] ? address : NULL;   /* the checked address: no second DNS answer */
    if (barred) outcome = ESP_ERR_NOT_ALLOWED;
    else if (outcome == ESP_OK) outcome = cap_https_get_stream_meta(j->url, &j->meta, cam_sink, j);
    if (j->meta.status == 400) barred = "query";   /* the server refused w, h or fmt */
    cam_done_t done = { .slot = j->slot, .box = j->box, .src = j->src, .expires_s = j->expires_s, .status = j->meta.status,
                        .err = outcome, .buf = j->buf,
                        .lent = j->lent, .len = j->len, .expect = j->meta.length,
                        .retry_after = j->meta.retry_after, .refused = j->refused, .barred = barred };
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

/* A fetch that did not end in a whole frame: its buffers go back, a refusal is reported. */
static void cam_missed(const cam_done_t *d, cam_t *c, int64_t soonest)
{
    if (d->len && d->buf == d->lent) {   /* the frame on the glass, written over in part: neither picture */
        plug_image_put(d->slot, d->buf, 0);   /* so the renderer drops it */
        if (c) c->etag[0] = '\0';
    } else {
        plug_image_abandon(d->buf);
    }
    if (d->barred) {
        s_cam_log.barred++;
        char json[96];
        snprintf(json, sizeof json, "{\"t\":\"refused\",\"what\":\"image\",\"why\":\"%s\",\"n\":%u}", d->barred,
                 s_cam_log.barred);
        if (c && c->barred != c->src) report_json(json);   /* once a link; every one counted */
        if (c) c->barred = c->src;
        if (c && d->status == 400) c->due_ms = soonest + CAMERA_NO_ROOM_MS;   /* the same ask gets the same 400 */
        return;
    }
    if (!d->refused) return;
    if (c) c->due_ms = soonest + CAMERA_NO_ROOM_MS;
    refuse("image", d->expect > 0 ? "no_room" : "no_length", d->expect > 0 ? (size_t) d->expect : 0);
}

/* A live picture not confirmed for its time is taken off the glass, and asked for whole. A frame lent to a fetch waits
 * for that answer. @req PLG-95 */
static void camera_expire(cam_t *camera, int64_t now)
{
    if (!camera->expires_s || now < camera->expires_s * 1000LL) return;
    size_t bytes;
    void *frame = plug_image_lend(camera->slot, &bytes);
    if (!frame) return;
    plug_image_put(camera->slot, frame, 0);   /* no frame: the renderer drops to the placeholder */
    camera->etag[0] = '\0';
    camera->expires_s = 0;
}

/* A whole frame to the renderer: drawn, its ETag kept for the box it was asked for, or refused and reported. */
static void camera_draw(const cam_done_t *done, cam_t *camera)
{
    if (done->slot & SINCE_SLOT) {   /* a check's frame is not for the glass */
        plug_image_abandon(done->buf);
        memcpy(camera->etag, done->etag, sizeof camera->etag);
        since_confirm(done->src);
        return;
    }
    if (plug_image_put(done->slot, done->buf, done->len)) {
        camera->expires_s = done->expires_s;
        since_confirm(done->src);
        if (done->box == camera->box) memcpy(camera->etag, done->etag, sizeof camera->etag);   /* not another size's */
        return;
    }
    if (done->buf == done->lent) camera->etag[0] = '\0';   /* the frame it was written into is gone */
    refuse("image", "header", done->len);
}

/* When `camera` is asked for next, `now` its answer: as its Retry-After says, else at once after a new frame, else after a
 * wait that doubles from CAMERA_RETRY_MS to CAMERA_NO_ROOM_MS. */
static int64_t camera_next_due(cam_t *camera, const cam_done_t *done, bool whole, int64_t now)
{
    int64_t earliest = done->slot & SINCE_SLOT ? now + SINCE_CHECK_MS : now;
    if (whole || done->retry_after >= 0) {
        camera->wait_ms = 0;
        int64_t asked = now + (done->retry_after >= 0 ? (int64_t) done->retry_after * 1000 : 0);
        return asked > earliest ? asked : earliest;
    }
    camera->wait_ms = camera->wait_ms ? camera->wait_ms * 2 : CAMERA_RETRY_MS;
    if (camera->wait_ms > CAMERA_NO_ROOM_MS) camera->wait_ms = CAMERA_NO_ROOM_MS;
    return now + camera->wait_ms > earliest ? now + camera->wait_ms : earliest;
}

/* A fetch that came back: a whole 200 is drawn, a 304 costs nothing. */
static void cam_took(const cam_done_t *d)
{
    cam_t *c = since_camera(d->slot);
    int64_t answered_ms = now_ms();
    if (d->lent != d->buf) plug_image_abandon(d->lent);   /* lent and not needed: given back */
    bool whole = d->err == ESP_OK && d->status == 200 && !d->refused && d->buf && (int64_t) d->len == d->expect;
    if (c) {
        c->done_ms = answered_ms;
        c->due_ms = camera_next_due(c, d, whole, answered_ms);
    }
    if (whole && c) camera_draw(d, c);
    else cam_missed(d, c, answered_ms);
    if (c && d->err == ESP_OK && d->status == 304) {
        c->expires_s = d->expires_s;
        since_confirm(d->src);
    }
    /* hazard: last, after every wait an answer sets: a link that changed while it was out waits none of them */
    if (c && c->changed && c->due_ms > answered_ms + CAM_CHANGE_GAP_MS) c->due_ms = answered_ms + CAM_CHANGE_GAP_MS;
}

/* Slots gone from the glass are forgotten, before anything is counted over
 * CAM_SLOTS, so a replaced document never looks over for a tick; the linked
 * images on the glass are returned. */
static size_t cam_forget(void)
{
    bool seen[CAM_SLOTS] = { false };
    plug_image_want_t w;
    size_t wanted = 0;
    for (; plug_image_want(wanted, &w); wanted++) {
        cam_t *c = cam_of(w.slot, false);
        if (c) seen[c - s_cam] = true;
    }
    for (size_t i = 0; i < CAM_SLOTS; i++)
        if (!seen[i]) s_cam[i].slot = 0;
    return wanted;
}

/* A link or a drawn box that changed (a new view, a rotation, a layout) is due
 * CAM_CHANGE_GAP_MS after the slot's last fetch, whatever wait it was in. A new link is
 * still revalidated with the slot's ETag, so a token rotation costs a 304; a new
 * box asks for a new size, so its ETag goes. One that has to wait for an earlier
 * fetch is folded into the next and counted. @req PLG-95 */
static void camera_note_link(cam_t *camera, const plug_image_want_t *want, int64_t now)
{
    uint32_t link = cam_hash(want->src), box = (uint32_t) want->w << 16 | want->h;
    bool resized = camera->src && box != camera->box;
    if (resized) camera->etag[0] = '\0';
    if (resized || (camera->src && link != camera->src)) {
        int64_t due = camera->done_ms + CAM_CHANGE_GAP_MS;
        if (now < due || plug_working()) s_cam_log.folded++;
        if (camera->due_ms > due) camera->due_ms = due;
        camera->changed = true;
    }
    camera->src = link;
    camera->box = box;
}

/* `want`'s link with the size and format asked for: the drawn box, each side 1..CAMERA_SIDE_MAX and at most
 * CAMERA_AREA_MAX pixels. Returns the bytes of the largest frame that box can bring. @req PLG-95 */
static size_t camera_url(char *url, size_t room, const plug_image_want_t *want)
{
    unsigned width = want->w ? want->w : 1, height = want->h ? want->h : 1;
    if (width > CAMERA_SIDE_MAX) width = CAMERA_SIDE_MAX;
    if (height > CAMERA_SIDE_MAX) height = CAMERA_SIDE_MAX;
    if (width * height > CAMERA_AREA_MAX) {   /* both sides over 512: halved, the aspect kept */
        width /= 2;
        height /= 2;
    }
    char joint = strchr(want->src, '?') ? '&' : '?';
    snprintf(url, room, "%s%cw=%u&h=%u&fmt=" CAMERA_FORMAT, want->src, joint, width, height);
    return CAMERA_HEADER + (size_t) width * height * 2;
}

/* A fetch for `w`, started only when the largest frame its box can bring fits in free memory or, lent then, in the
 * frame on the glass; else refused and asked for again after CAMERA_NO_ROOM_MS. */
static void cam_submit(cam_t *c, const plug_image_want_t *w, int64_t now)
{
    size_t room = strlen(w->src) + CAMERA_QUERY_ROOM;
    cam_job_t *job = plug_heap_room(sizeof *job + room) ? malloc(sizeof *job + room) : NULL;
    if (!job) return;
    uint32_t stand = link_stand(w->src);   /* counted from the request, so a late answer is no newer than it is */
    *job = (cam_job_t) { .slot = w->slot, .box = c->box, .src = cam_hash(w->src),
                         .expires_s = stand ? (uint32_t) (now / 1000) + stand : 0 };
    size_t most = camera_url(job->url, room, w);
    void *probe = plug_image_begin(most);
    plug_image_abandon(probe);
    if (!probe) job->lent = plug_image_lend(w->slot, &job->lent_len);   /* only then: a lent frame cannot expire */
    if (!probe && !(job->lent && job->lent_len >= most)) {
        plug_image_abandon(job->lent);
        free(job);
        c->due_ms = now + CAMERA_NO_ROOM_MS;
        refuse("image", "no_room", most);
        return;
    }
    memcpy(job->inm, c->etag, sizeof job->inm);
    job->meta.if_none_match = job->inm[0] ? job->inm : NULL;
    if (!plug_submit(cam_fetch, job)) {
        plug_image_abandon(job->lent);
        free(job);
        return;
    }
    c->changed = false;
}

/* What the waits hid reaches up/lumilang/report: folded link changes every
 * CAM_REPORT_MS while there are any, more linked images than slots once. */
static void cam_report(int64_t now, bool over, size_t wanted)
{
    if (over && !s_cam_log.over) refuse("image", "slots", wanted);
    s_cam_log.over = over;
    if (!s_cam_log.folded || now - s_cam_log.report_ms < CAM_REPORT_MS) return;
    char json[96];
    snprintf(json, sizeof json, "{\"t\":\"folded\",\"what\":\"image\",\"links\":%u,\"ms\":%u}", s_cam_log.folded,
             (unsigned) CAM_CHANGE_GAP_MS);
    report_json(json);
    s_cam_log.folded = 0;
    s_cam_log.report_ms = now;
}

/* The result of a fetch, if one waits: its buffers are the renderer's again. True when one was taken. */
static bool camera_collect(void)
{
    size_t size;
    const cam_done_t *done = plug_take(&size);
    if (done && size == sizeof *done) cam_took(done);
    return done != NULL;
}

/* Whether a picture of the link hashed `link` is on the glass and fetched: its fetches say its age. */
static bool camera_shows(uint32_t link)
{
    for (size_t i = 0; i < CAM_SLOTS; i++)
        if (s_cam[i].slot && s_cam[i].src == link) return true;
    return false;
}

/* A read key's live link with no picture fetched, due before `first` (NULL: none is): its own want into `want`. */
static cam_t *since_next(cam_t *first, int64_t now, plug_image_want_t *want)
{
    cam_t *next = NULL;
    for (size_t i = 0; s_server && i < s_since_count; i++) {
        since_t *since = &s_since[i];
        if (!since->link || since_camera(SINCE_SLOT | cam_hash(since->link)) != &since->camera) continue;   /* one a link */
        if (camera_shows(cam_hash(since->link)) || now < since->camera.due_ms) continue;
        if (first && since->camera.done_ms >= first->done_ms) continue;
        first = next = &since->camera;
        next->src = cam_hash(since->link);
        next->box = (uint32_t) SINCE_BOX << 16 | SINCE_BOX;
        *want = (plug_image_want_t) { .slot = SINCE_SLOT | next->src, .src = since->link,
                                      .w = SINCE_BOX, .h = SINCE_BOX };
    }
    return next;
}

/* The slot due longest since its last answer, fetched on the worker, so one fast camera never starves another; never
 * in the tick that took a frame, so the next is asked for once this LVGL pass has drawn it. */
static void cam_tick(void)
{
    bool idle = !plug_working();   /* hazard: asked before the take, so no result is published between them and lost */
    idle = !camera_collect() && idle;
    int64_t now = now_ms();
    size_t wanted = cam_forget(), next = SIZE_MAX;
    cam_t *first = NULL;
    bool over = false;
    plug_image_want_t w;
    for (size_t i = 0; plug_image_want(i, &w); i++) {
        cam_t *c = cam_of(w.slot, true);
        if (!c) over = true;
        else {
            camera_note_link(c, &w, now);
            camera_expire(c, now);
            if (now >= c->due_ms && (!first || c->done_ms < first->done_ms)) {
                first = c;
                next = i;
            }
        }
    }
    cam_t *check = since_next(first, now, &w);
    if (check) {
        if (idle) cam_submit(check, &w, now);
    } else if (first && idle && plug_image_want(next, &w)) {
        cam_submit(first, &w, now);
    }
    cam_report(now, over, wanted);
}

/* While another app has the screen (UI task): a live new document brings
 * this one to the front if plug_front() allows it, else says it is held.
 * The doc stays in the box until this app is opened. @req PLG-94 */
static void watch(void)
{
    follow_revision();   /* a sleeper's wake runs with this app out of the front */
    follow_sources();
    if (!s_box_front) return;
    char name[sizeof s_box_name], json[160];
    cap_control_critical_enter();
    bool front = s_box_front;
    memcpy(name, s_box_name, sizeof name);
    s_box_front = false;
    cap_control_critical_exit();
    const char *held = NULL;
    if (!front || plug_front(&held) || !held) return;
    snprintf(json, sizeof json, "{\"t\":\"held\",\"id\":\"%s\",\"shown\":false,\"why\":\"app %s in use\"}",
             name, held);
    report_json(json);
}

/* The core is told the hashes once this screen has built what they stand for. */
static void note_when_drawn(void)
{
    const plug_entry_t *active = plug_active();
    if (!s_note_due || !s_server || s_unreported || !active || active->api != &lumilang_remote_api) return;
    note_revision();
}

/* A refusal does not pass by itself: past this the setup screen says it in place of a document that looks alive. */
#define REFUSED_SHOWS_US (30 * 1000000LL)

static void follow_refusal(bool link)
{
    static int64_t s_refused_us;
    int64_t now = esp_timer_get_time();
    if (!s_server || link || cap_mqtt_state(NULL) != CAP_MQTT_REFUSED) {
        s_refused_us = 0;
    } else if (!s_refused_us) {
        s_refused_us = now;
    } else if (now - s_refused_us > REFUSED_SHOWS_US) {
        plug_doc_free(s_doc);
        s_doc = NULL;
        ask_again();
        s_repaint = s_dirty = true;
    }
}

static void tick(void)
{
    bool link = cap_mqtt_connected();
    follow_refusal(link);
    const char *why = s_conn_why;
    follow_sources();
    bool mail = take_mail();
    cap_mqtt_state_t conn = s_server ? s_conn : cap_mqtt_state(&why);   /* only while the setup screen shows */
    bool known = s_heard, demo = !s_server && conn == CAP_MQTT_UP;
    since_follow();
    bool net = !s_server && conn == CAP_MQTT_UNSET && cap_tcp_up() == ESP_OK;   /* what the unset words turn on */
    bool changed = mail || link != s_link || s_dirty ||
                   (!s_server && (conn != s_conn || why != s_conn_why || known != s_known || net != s_net));
    s_repaint = s_repaint || demo != s_demo;   /* the placeholder changed documents */
    s_link = link;
    s_conn = conn;
    s_conn_why = why;
    s_known = known;
    s_net = net;
    s_demo = demo;
    s_dirty = false;
    if (changed) {
        refresh();
    }
    if (s_unreported) {
        report();
    }
    note_when_drawn();
    follow_revision();
    cam_tick();
}

#define EMIT_HEAD "{\"doc\":\"%s\",\"v\":\"%s\""
#define EMIT_VALUE ",\"from\":\"%s\",\"value\":%s"
#define EMIT_STAMP ",\"o\":\"%c\",\"n\":%u"
#define EMIT_DROPPED ",\"dropped\":%u"
#define EMIT_VERB_ROOM 64   /* bytes of a verb and of a field kept, with their NUL */
#define EMIT_FROM_ROOM 40
/* Every piece at its longest: id, verb and field fill their buffers, stamp and drop count take ten digits; short of it `used` wraps past the buffer. */
#define EMIT_ROOM (sizeof EMIT_HEAD + sizeof EMIT_VALUE + sizeof EMIT_STAMP + sizeof EMIT_DROPPED + 2 * 10 + \
                   (sizeof s_id - 1) + (EMIT_VERB_ROOM - 1) + (EMIT_FROM_ROOM - 1) + sizeof "}")

/* `value` is JSON already: a number, or a field's text quoted and escaped. A report the heap has no room for is
 * dropped and counted, never cut. */
static void emit(const char *verb, const char *from, const char *value)
{
    if (!s_server) return;   /* the setup screen and the demo never publish @req PLG-106 */
    char verb_safe[EMIT_VERB_ROOM], from_safe[EMIT_FROM_ROOM];
    size_t cap = EMIT_ROOM + (value ? strlen(value) : 0);
    char *json = malloc(cap);
    if (!json) {
        s_dropped++;
        return;
    }
    cap_control_json_safe(verb_safe, sizeof(verb_safe), verb);
    cap_control_json_safe(from_safe, sizeof(from_safe), from ? from : "");
    int used = snprintf(json, cap, EMIT_HEAD, s_id, verb_safe);
    if (value) used += snprintf(json + used, cap - used, EMIT_VALUE, from_safe, value);
    char origin = 0;
    unsigned stamp = from ? plug_stamp_emit(from, &origin) : 0;   /* PRO-7: only a shared key's report */
    if (stamp) used += snprintf(json + used, cap - used, EMIT_STAMP, origin, stamp);
    if (s_dropped) {
        used += snprintf(json + used, cap - used, EMIT_DROPPED, s_dropped);
    }
    snprintf(json + used, cap - used, "}");
    if (cap_mqtt_publish("lumilang/emit", json, strlen(json), 0, false)) {
        s_dropped = 0;
    } else {
        s_dropped++;
    }
    memset(json, 0, cap);   /* it may hold a field's secret */
    free(json);
}

static void event(const char *verb)
{
    if (!s_server && verb && !strcmp(verb, VERB_PAIR)) {   /* the setup screen's own key; a server's screen pairs nothing */
        cap_mqtt_join_ask();
        return;
    }
    emit(verb, NULL, NULL);
}

static void event_value(const char *verb, const char *from, double value)
{
    char num[24];
    snprintf(num, sizeof(num), "%.6g", value);
    emit(verb, from, num);
}

/* A field's text as a JSON string, the same report a number makes; a secret one is wiped from the stack after.
 * @req UI-106 */
static void event_text(const char *verb, const char *from, const char *text, bool secret)
{
    size_t cap = 3 + 6 * strlen(text ? text : "");   /* each byte at most \u00XX, and the quotes */
    char *quoted = malloc(cap);
    if (!quoted) {
        s_dropped++;
        return;
    }
    size_t at = 0;
    quoted[at++] = '"';
    for (const unsigned char *byte = (const unsigned char *) (text ? text : ""); *byte; byte++) {
        if (*byte == '"' || *byte == '\\') quoted[at++] = '\\';
        if (*byte < 0x20) at += (size_t) snprintf(quoted + at, cap - at, "\\u%04x", *byte);
        else quoted[at++] = (char) *byte;
    }
    quoted[at++] = '"';
    quoted[at] = '\0';
    emit(verb, from, quoted);
    if (secret) memset(quoted, 0, cap);
    free(quoted);
}

/* The server's zone, retained, and its time, live: `{"posix", "utc"}`, each optional, one needed (HA-40). MQTT task.
 * @req HA-40 */
static void on_time(const char *leaf, char *msg, size_t n)
{
    (void) leaf;
    s_heard = true;
    static const char *const paths[] = {"/posix", "/utc"};
    json_pick_t *told = msg ? json_pick_read(paths, 2, msg, strnlen(msg, n)) : NULL;
    const char *rule = json_pick_first(told, 0, JSON_STREAM_STRING);
    const char *utc = json_pick_first(told, 1, JSON_STREAM_NUMBER);
    json_stream_kind_t kind;
    bool timed = json_pick_has(told, 1, &kind);
    if (rule ? cap_time_zone(rule) != ESP_OK : !timed) refuse("time", "zone", n);
    if (timed && cap_time_server(utc ? (int64_t) strtoul(utc, NULL, 10) : 0) != ESP_OK) refuse("time", "utc", n);   /* whole seconds; overflow and "-1" read ULONG_MAX, refused */
    json_pick_close(told);
    free(msg);
}

/* 16 lowercase hex digits, as Home Assistant writes a hash. */
static bool hex64(const char *text, uint64_t *out)
{
    if (!text || strlen(text) != 16) return false;
    uint64_t value = 0;
    for (const char *character = text; *character; character++) {
        int digit = *character >= '0' && *character <= '9' ? *character - '0' : *character >= 'a' && *character <= 'f' ? *character - 'a' + 10 : -1;
        if (digit < 0) return false;
        value = value << 4 | (uint64_t) digit;
    }
    *out = value;
    return true;
}

/* `{"r","doc","state"}`, retained. A sleeper that finds its record's two hashes has nothing to fetch. MQTT task. */
static void on_rev(const char *leaf, char *message, size_t bytes)
{
    (void) leaf;
    s_heard = true;
    static const char *const paths[] = {"/r", "/doc", "/state"};
    json_pick_t *rev = message ? json_pick_read(paths, 3, message, strnlen(message, bytes)) : NULL;
    const char *counter = json_pick_first(rev, 0, JSON_STREAM_NUMBER);
    double count = counter ? strtod(counter, NULL) : -1;
    uint64_t document = 0, state = 0;
    bool same = hex64(json_pick_first(rev, 1, JSON_STREAM_STRING), &document) &&
                hex64(json_pick_first(rev, 2, JSON_STREAM_STRING), &state) &&
                document == s_known_document && (state ^ sources_hash()) == s_known_state;
    if (count >= 0 && count < 4294967295.0) s_rev_counter = (uint32_t) count;
    json_pick_close(rev);
    free(message);
    s_rev_verdict = same ? REV_SAME : REV_DIFFERENT;
}

/* State before document: the broker replays retained messages in subscription order, and a document built before its state
 * shows every page, which the pool cannot hold. @req PWR-6 */
static bool subscribe_screen(void)
{
    bool ok = cap_mqtt_subscribe_pieces("lumilang/state", SIZE_MAX, on_state) &&
              cap_mqtt_subscribe_pieces("lumilang/patch", SIZE_MAX, on_state) &&
              cap_mqtt_subscribe_pieces("lumilang/theme", SIZE_MAX, on_theme) &&
              cap_mqtt_subscribe_pieces("lumilang/doc", SIZE_MAX, on_doc);
    if (!ok) {
        cap_mqtt_unsubscribe_pieces(on_doc);
        cap_mqtt_unsubscribe_pieces(on_state);
        cap_mqtt_unsubscribe_pieces(on_theme);
    }
    return ok;
}

/* UI task: the verdict of `rev`, or the wait for it running out, decides whether the screen is fetched. */
static void follow_revision(void)
{
    if (!s_deferred) return;
    if (!s_deferred_since_us && cap_mqtt_connected()) s_deferred_since_us = esp_timer_get_time();
    rev_verdict_t verdict = s_rev_verdict;
    bool late = s_deferred_since_us && esp_timer_get_time() - s_deferred_since_us > REV_WAIT_US;
    if (verdict == REV_SAME) {
        s_deferred = false;
        cap_control_rev_skip();
    } else if (verdict == REV_DIFFERENT || late) {
        s_deferred = false;
        if (!subscribe_screen()) refuse("doc", "subscribe", 0);
    }
}

static esp_err_t init(void)
{
    bool sleeper = s_sleeper = cap_control_sleep_kind() != CAP_CONTROL_SLEEP_NONE;
    s_deferred = sleeper && cap_control_rev_known(&s_known_document, &s_known_state);
    bool ok = cap_mqtt_subscribe("config/time", 256, on_time) &&
              cap_mqtt_subscribe_pieces(SOURCE_LEAF "+", SIZE_MAX, on_source) &&   /* before `rev`, which hashes them */
              (!sleeper || cap_mqtt_subscribe("lumilang/rev", 256, on_rev)) &&
              (s_deferred || subscribe_screen());
    plug_watch(watch);
    if (!ok) {
        cap_mqtt_unsubscribe(on_rev);
        cap_mqtt_unsubscribe(on_time);
        cap_mqtt_unsubscribe_pieces(on_doc);
        cap_mqtt_unsubscribe_pieces(on_state);
        cap_mqtt_unsubscribe_pieces(on_theme);
        cap_mqtt_unsubscribe_pieces(on_source);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void stop(void)
{
    camera_collect();    /* a result left untaken is dropped with the buffers it holds */
    s_dirty = true;   /* the next open paints with state again */
}

const plug_api_t lumilang_remote_api = {
    .init        = init,
    .view        = view,
    .event       = event,
    .event_value = event_value,
    .event_text = event_text,
    .stop        = stop,
    .tick        = tick,
};
