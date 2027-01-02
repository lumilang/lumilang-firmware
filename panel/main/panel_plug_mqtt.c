/*
 * @req PLG-46
 *
 * A plugin module received over the debug broker, streamed into PluginFS.
 * See panel_plug_mqtt.h for what this is, what it deliberately does not do,
 * and the seam it leaves for a future loader.
 */
#include "panel_plug_mqtt.h"

/* ESP_PLATFORM for the reason panel_ota_mqtt.c and panel_mqtt_log.c both
 * give: harness.py reads PANEL_SRCS without seeing the if/else around it,
 * so the host tier compiles this file too. PANEL_MQTT_PLUG is its own
 * opt-in, separate from PANEL_MQTT_OTA at the preprocessor level even
 * though it depends on PANEL_MQTT_OTA's approval at runtime (see
 * panel_plug_mqtt_bind() below) - a board this file writes flash on must be
 * absent from an image exactly the way panel_ota_mqtt.c's own receiver is,
 * not merely refuse at runtime. */
#if defined(ESP_PLATFORM) && defined(PANEL_MQTT_PLUG)

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "panel.h"
#include "panel_mqtt_core.h"
#include "panel_ota_mqtt.h"
#include "plug.h"
#include "plug_requires.h"
#include "ctrl_channel.h"     /* ctrl_caps(): what this panel announces */
#include "panel_plug_install.h"
#include "panel_plugfs.h"
#include "pluginfs.h"
#include "push_header.h"

static const char *TAG = "plugmqtt";

/* A begin header with 7 `requires` and 7 `set` members is about 1400 bytes; a longer one is refused unread. */
#define HEADER_MAX 2048


enum { ST_NONE = 0, ST_BEGIN, ST_DATA, ST_END, ST_REMOVE };

static struct {
    bool   bound;
    char   base[56];            /* "disp/<id>/dn/plug/" */
    size_t basen;
    char   filter[64];
    panel_plug_mqtt_say_t say;
    void  *ctx;

    int    stream;

    char     plugin_id[PLUGINFS_PLUGIN_ID_LEN];
    int64_t  touched_us;

    /* The chunk now arriving: its four-byte offset prefix, assembled across
     * fragments exactly as panel_ota_mqtt.c's do_data() already does. */
    mqtt_core_chunk_t chunk;

    char    *text;              /* heap, one text message long, while it arrives */
    size_t   textcap;
    int      textn;
    bool     text_over;

    int64_t  complained_us;
} s;

/* Everything this file decides is published on disp/<id>/up/plug and
 * logged, the same discipline panel_ota_mqtt.c's say() uses and for the
 * same reason: a refusal nobody can read is a push nobody answered. */
static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", line);
    if (s.say) {
        s.say(s.ctx, line);
    }
}

/* Rate limited: a publisher mid-push against a receiver that has already
 * given up produces a message per chunk, and a flood on up/plug is how the
 * one line that says why gets lost. */
static void complain(const char *what)
{
    if (panel_ota_mqtt_rate_gate(&s.complained_us, esp_timer_get_time(), 2000000LL)) {
        say("refused: %s", what);
    }
}

/* Gives up the write session PluginFS has open, if any; a harmless no-op with
 * none, or with no storage. */
static void drop_active(void)
{
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs != NULL) {
        pluginfs_write_abort(fs, &fs->session);
    }
}

/* The plug_requires_in_image_fn this file wires in: "present in the running
 * image's linked set" is plug_find() != NULL for a real board. Kept as its
 * own named function (not an inline lambda - C has none) so it reads at the
 * call site as what it is, not as a cast. @req PLG-47 */
static bool in_running_image(const char *plugin_id)
{
    return plug_find(plugin_id) != NULL;
}

/* Whether every `requires` entry is present, installed or in this push, saying why not. @req PLG-47 */
static bool requires_present(const push_plugin_t *plugin)
{
    int bad = plug_requires_first_unsatisfied(panel_plugfs_fs(), in_running_image, plugin->required_ids,
                                              plugin->required_count, plugin->id, plugin->member_ids,
                                              plugin->member_count);
    if (bad >= 0) {
        say("refused: requires '%s', which is not present in this "
            "image's linked set, not already installed on this "
            "device, and not part of this same push", plugin->required_ids[bad]);
        return false;
    }
    return true;
}

/* plug_install_cap_announced() in push_header_caps()'s shape. @req PLG-103 */
static bool cap_announced(const char *name, const void *announced)
{
    return plug_install_cap_announced(announced, name);
}

/* The three-way "which pluginfs call opens this session" decision @req
 * PLG-47 added to do_begin(): a fresh multi-member set, a sibling's own
 * reservation from an earlier set-admission begin resumed, or an ordinary
 * fresh single install - pulled into its own function because this
 * decision, not the parsing/dependency-check prefix around it, is where
 * most of do_begin()'s own length and branching lived (complexcheck.py's
 * gate). Says why itself on refusal (the two shapes need different
 * messages - a set's own admission failure names the member count, a
 * single session's failure does not) and returns false; on success returns
 * true with `*handle` set, exactly as if the caller had made the pluginfs
 * call directly. */
static bool open_write_session(const push_plugin_t *plugin, const char *filename, pluginfs_write_handle_t **handle)
{
    pluginfs_t *fs = panel_plugfs_fs();
    pluginfs_err_t rc;
    const char *id = plugin->id;
    const uint8_t *want = plugin->want;
    int member_count = plugin->member_count;
    if (member_count > 0) {
        /* Resolving requires named more than one plugin to install as a
         * unit - place the whole set atomically before any member (this
         * one included) may stream a byte. @req PLG-47 */
        pluginfs_set_member_t members[1 + PUSH_HEADER_LIST_MAX];
        char siblings_filenames[PUSH_HEADER_LIST_MAX][PLUGINFS_FILENAME_LEN];
        members[0] = (pluginfs_set_member_t){ id, filename, plugin->size, plugin->version, want };
        for (int member = 0; member < member_count; member++) {
            const char *member_id = plugin->member_ids[member];
            int written = snprintf(siblings_filenames[member], sizeof(siblings_filenames[member]), "%s.wasm", member_id);
            if (written < 0 || (size_t) written >= sizeof(siblings_filenames[member])) {
                say("refused: set member '%s' has an id too long for a file name", member_id);
                return false;
            }
            members[1 + member] = (pluginfs_set_member_t){
                member_id, siblings_filenames[member], plugin->member_sizes[member], plugin->member_versions[member],
                plugin->member_digests[member],
            };
        }
        rc = pluginfs_write_begin_set(fs, members, (size_t)(1 + member_count), NULL, NULL);
        if (rc != PLUGINFS_OK) {
            say("refused: the %d-member set (including '%s') would not all "
                "fit even after defrag (%s)", 1 + member_count, id, panel_plugfs_error_name(rc));
            return false;
        }
        rc = pluginfs_write_resume(fs, id, want, handle);
    } else if (pluginfs_find_reserved(fs, id) != NULL) {
        /* A sibling reservation from an earlier set-admission begin -
         * resume it rather than reserving fresh space a second time, which
         * would leave two dirty entries for the same id. @req PLG-47 */
        rc = pluginfs_write_resume(fs, id, want, handle);
    } else {
        rc = pluginfs_write_begin(fs, id, filename, plugin->size, plugin->version, want, NULL, NULL, handle);
    }
    if (rc != PLUGINFS_OK) {
        say("refused: pluginfs would not open a write session for '%s' (%s)",
            id, panel_plugfs_error_name(rc));
        return false;
    }
    return true;
}

static void do_begin(const char *json)
{
    int64_t now = esp_timer_get_time();

    /* Reuses panel_ota_mqtt.c's own per-board approval rather than a second
     * enrollment step - see panel_plug_mqtt.h. Checked before anything is
     * parsed or opened, the same order do_begin() in that file uses. */
    if (strcmp(panel_ota_mqtt_approval(), "approved") != 0) {
        say("refused: this board is not an approved deployment target. "
            "Plugin push reuses firmware push's own approval - publish "
            "this board's id to dn/ota/approve first.");
        return;
    }
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs == NULL) {
        say("refused: no persistent plugin storage on this target (no "
            "`storage` partition on this build)");
        return;
    }

    if (fs->busy) {
        if (now - s.touched_us < PANEL_MQTT_STALE_US) {
            say("refused: a push for '%s' is already running (%u/%u bytes) - "
                "send dn/plug/end with `abort` first",
                s.plugin_id, (unsigned) fs->session.written,
                (unsigned) fs->session.total_length);
            return;
        }
        drop_active();
        say("superseded: the previous push went quiet");
    }

    push_header_t header;
    if (!push_header_read(&header, json, strlen(json))) {
        say("refused: the header is not JSON");
        return;
    }
    push_plugin_t plugin;
    const char *why = push_header_plugin(&header, &plugin);
    char missing[24];
    /* A python app (PLG-103) is a document; anything else is a module. */
    bool document = header.kind && !strcmp(header.kind, "python");
    bool announced = !why && push_header_caps(&header, cap_announced, ctrl_caps(), missing, sizeof missing);
    push_header_close(&header);
    if (why) {
        say("refused: %s", why);
        return;
    }
    if (!requires_present(&plugin)) {
        return;
    }
    if (!announced) {
        say("refused: '%s' needs the capability '%s', which this panel does not announce%s", plugin.id, missing, plug_install_missing_hint(missing));
        return;
    }
    char filename[PLUGINFS_FILENAME_LEN];
    snprintf(filename, sizeof(filename), document ? "%s.json" : "%s.wasm", plugin.id);

    pluginfs_write_handle_t *handle = NULL;
    if (!open_write_session(&plugin, filename, &handle)) {
        return;
    }

    snprintf(s.plugin_id, sizeof(s.plugin_id), "%s", plugin.id);
    s.touched_us = now;
    s.complained_us = 0;
    mqtt_core_chunk_reset(&s.chunk);

    say("begin: %u bytes -> pluginfs '%s', version %s",
        (unsigned) plugin.size, s.plugin_id, plugin.version);
}

static void do_data(const char *d, int n, int off, int total)
{
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs == NULL || !fs->busy) {
        complain("no transfer open - publish dn/plug/begin first");
        return;
    }
    s.touched_us = esp_timer_get_time();

    mqtt_core_chunk_status_t status = mqtt_core_chunk(&s.chunk, &d, &n, off, total, fs->session.written, say);
    if (status == MQTT_CORE_CHUNK_WAIT) {
        return;                 /* still assembling the prefix; more to come */
    }
    if (status == MQTT_CORE_CHUNK_REFUSED) {
        drop_active();
        return;
    }
    if (n > 0) {
        /* pluginfs_write_chunk() leaves the session open on every error it
         * returns (pluginfs.h's own comment on this call) - drop_active()
         * always aborts, unlike panel_ota_mqtt.c's write_bytes() which only
         * drops on esp_ota_write() failure, because esp_ota_write() closes
         * its own handle on some of its own error paths and this call never
         * does. */
        pluginfs_err_t status = pluginfs_write_chunk(fs, &fs->session, d, (uint32_t) n);
        if (status != PLUGINFS_OK) {
            say("refused: pluginfs write failed at %u (%s)",
                (unsigned) fs->session.written, panel_plugfs_error_name(status));
            drop_active();
        }
    }
}

static void do_end(const char *verb)
{
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs == NULL || !fs->busy) {
        complain("no transfer open");
        return;
    }
    if (!strcmp(verb, "abort")) {
        drop_active();
        say("aborted: asked to");
        return;
    }

    char id[PLUGINFS_PLUGIN_ID_LEN];
    snprintf(id, sizeof(id), "%s", s.plugin_id);
    uint32_t declared = fs->session.total_length;
    /* pluginfs_write_end() closes the session itself on every path -
     * success, a short write, a digest mismatch - so unlike do_data()'s
     * failures, nothing here calls drop_active() after this line. */
    pluginfs_err_t status = pluginfs_write_end(fs, &fs->session);
    if (status != PLUGINFS_OK) {
        say("refused: pluginfs would not finalize '%s' (%s)", id, panel_plugfs_error_name(status));
        return;
    }

    const plug_entry_t *p = plug_find(id);
    if (p == NULL) {
        say("installed: '%s' (%u bytes) written to pluginfs - not part of "
            "this image's linked set, so no origin override to record",
            id, (unsigned) declared);
        return;
    }

    const struct plugstore_entry *stored = pluginfs_find(fs, id);
    plug_mark_pushed(p, stored ? stored->sha256 : NULL, stored ? sizeof(stored->sha256) : 0);
    panel_ota_hold(true);

    /* @req PLG-50 - the loader. Every id in the linked set now has an
     * origin override recorded regardless; whether it also actually runs
     * depends on whether this specific plugin published a reload() at all
     * (one plugin does today - plug.h's own comment on why). Reading
     * the bytes straight back out of the write this call just finalized,
     * rather than trusting `s.text`/a leftover pointer, is what lets this
     * block not care whether the push that got here was a plain begin or
     * a PLG-47 set admission. */
    if (p->api != NULL && p->api->reload != NULL && stored != NULL && stored->length > 0) {
        uint8_t *image = malloc(stored->length);
        if (image != NULL && pluginfs_read(fs, id, image, stored->length) == PLUGINFS_OK
            && p->api->reload(image, stored->length) == ESP_OK) {
            panel_plugfs_loaded_set(id, image, stored->length);
            say("loaded: '%s' (%u bytes) is now running the pushed bytes",
                id, (unsigned) declared);
            return;
        }
        /* reload() refused (or the read that fed it did): plug.h's own
         * ownership contract says the callee kept nothing, so this file
         * still owns `image` and must free it. */
        free(image);
    }
    say("installed: '%s' (%u bytes) is now recorded as running pushed "
        "bytes; the OTA watch is held while any override is live",
        id, (unsigned) declared);
}

/* dn/plug/remove: `{"id":"..."}`, no size/sha256/version - there is nothing
 * to stream, just an id already on this board's persistent storage to drop.
 * @req PLG-48
 *
 * Gated like do_begin() (approval): a board that will not accept unsigned
 * code over this broker should not take destructive instructions over it
 * either. The removal itself is panel_plugfs_remove_locked(). */
static void do_remove(const char *json)
{
    if (strcmp(panel_ota_mqtt_approval(), "approved") != 0) {
        say("refused: this board is not an approved deployment target - "
            "plugin removal reuses firmware push's own approval");
        return;
    }

    push_header_t body;
    if (!push_header_read(&body, json, strlen(json))) {
        say("refused: the remove body is not JSON");
        return;
    }
    char id[PLUGINFS_PLUGIN_ID_LEN];
    bool named = body.id && body.id[0] && strlen(body.id) < PLUGINFS_PLUGIN_ID_LEN;
    snprintf(id, sizeof(id), "%s", named ? body.id : "");
    push_header_close(&body);
    if (!named) {
        say("refused: the remove body names no plugin id, or one too long to store");
        return;
    }

    char why[120];
    if (!panel_plugfs_remove_locked(id, why, sizeof(why))) {
        say("refused: %s", why);
        return;
    }
    say("removed: '%s' is no longer on this board's persistent plugin storage",
        id);
}

/* --------------------------------------------------------------- the router */

bool panel_plug_mqtt_available(void) { return true; }

const char *panel_plug_mqtt_filter(void) { return s.filter; }

void panel_plug_mqtt_bind(const char *device_id, panel_plug_mqtt_say_t answer, void *ctx)
{
    if (s.bound) {
        return;
    }
    s.bound = true;
    s.say = answer;
    s.ctx = ctx;
    snprintf(s.base, sizeof(s.base), "disp/%s/dn/plug/",
             device_id ? device_id : "?");
    s.basen = strlen(s.base);
    snprintf(s.filter, sizeof(s.filter), "%s+", s.base);

    panel_plugfs_mount();
    ESP_LOGW(TAG, "plugin push over MQTT listens on %s; storage %s. This board is %s", s.filter,
             panel_plugfs_fs() != NULL ? "mounted" : "absent (every begin is refused)", panel_ota_mqtt_approval());
}

/* Which verb `verb`/`vn` (already known to be inside our own dn/plug/
 * subtree) names, or ST_NONE if it is not one of our four. @req PLG-48 */
/* In the order of the ST_ ids after ST_NONE. */
static const char *const VERBS[] = {"begin", "data", "end", "remove"};

static const char *verb_name(int stream)
{
    return VERBS[stream - ST_BEGIN];
}

/* Handles one fragment of the begin/end/remove (text) verbs: assembles it,
 * and once complete either refuses (too long) or dispatches to the verb's
 * own handler. Always consumes the fragment - the caller returns true
 * unconditionally after calling this. */
static void drop_text(void)
{
    free(s.text);
    s.text = NULL;
    s.textcap = 0;
}

/* A text message's buffer, sized from the length its first fragment states;
 * none when that is over the bound, which assembly then refuses. */
static bool open_text(int total)
{
    drop_text();
    s.textn = 0;
    s.text_over = false;
    s.textcap = total < HEADER_MAX ? (size_t) total + 1 : 0;
    if (s.textcap && !(s.text = malloc(s.textcap))) {
        s.textcap = 0;
        say("refused: no memory for a dn/plug/%s message", verb_name(s.stream));
        return false;
    }
    return true;
}

static void handle_text_verb(const char *data, int data_len, int offset, int total)
{
    if (!panel_ota_mqtt_assemble_text(s.text, s.textcap, &s.textn,
                                       &s.text_over, data, data_len, offset, total)) {
        return;                              /* more of it to come */
    }
    if (s.text_over) {
        say("refused: a dn/plug/%s message over %d bytes",
            verb_name(s.stream), HEADER_MAX);
    } else {
        switch (s.stream) {
        case ST_BEGIN:  do_begin(s.text); break;
        case ST_END:    do_end(s.text); break;
        case ST_REMOVE: do_remove(s.text); break;
        default: break;
        }
    }
    drop_text();
    s.stream = ST_NONE;
}

/* Runs `fn` (do_data(), or handle_text_verb() for begin/end/remove) under the
 * PluginFS lock, so every touch of it here is serialized against the other
 * tasks' reads (@req PLG-49). Refused while the store installer holds the one
 * write session: a push must not write into it. @req PLG-107 */
static void dispatch_locked(void (*fn)(const char *, int, int, int),
                             const char *data, int data_len, int offset, int total)
{
    panel_plugfs_lock();
    if (panel_plugfs_held()) {
        complain("a store install is writing - try again when it is done");
    } else {
        fn(data, data_len, offset, total);
    }
    panel_plugfs_unlock();
}

bool panel_plug_mqtt_data(const char *topic, int topic_len,
                          const char *data, int data_len,
                          int offset, int total)
{
    if (!s.bound) {
        return false;
    }
    if (offset == 0) {
        int routed = mqtt_core_route(s.base, s.basen, VERBS, (int) (sizeof VERBS / sizeof *VERBS), topic, topic_len);
        s.stream = routed > 0 ? routed : ST_NONE;
        if (routed < 0) {
            return false;
        }
        if (s.stream == ST_NONE) {
            complain("unknown verb under dn/plug/");
            return true;
        }
        if (s.stream == ST_BEGIN || s.stream == ST_END || s.stream == ST_REMOVE) {
            if (!open_text(total)) {
                s.stream = ST_NONE;
                return true;
            }
        }
    }
    switch (s.stream) {
    case ST_DATA:
        dispatch_locked(do_data, data, data_len, offset, total);
        return true;

    case ST_BEGIN:
    case ST_END:
    case ST_REMOVE:
        dispatch_locked(handle_text_verb, data, data_len, offset, total);
        return true;

    default:
        return false;                       /* a continuation of not-ours */
    }
}

void panel_plug_mqtt_reset(const char *why)
{
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs != NULL && fs->busy && !panel_plugfs_held()) {
        drop_active();
        say("aborted: %s", why ? why : "the link went away");
    }
    drop_text();
    s.stream = ST_NONE;
}

bool panel_plug_mqtt_arriving(char *id, size_t idn, uint32_t *written,
                              uint32_t *total)
{
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs == NULL) {
        return false;
    }
    panel_plugfs_lock();
    bool open = fs->busy;
    if (open) {
        snprintf(id, idn, "%s", s.plugin_id);
        *written = fs->session.written;
        *total   = fs->session.total_length;
    }
    panel_plugfs_unlock();
    return open;
}

bool panel_plug_mqtt_remove(const char *id, char *why, size_t whyn)
{
    bool gone = panel_plugfs_remove(id, why, whyn);
    if (gone) {
        /* On up/plug as well as on the screen: a plugin leaving this board is
         * exactly the kind of change a fleet reading that topic should not have
         * to infer from a later PLUGLIST. Said outside the lock - say()
         * publishes, and nothing PluginFS holds is needed to write a sentence. */
        say("removed: '%s' is no longer on this board's persistent plugin "
            "storage - asked for on the panel itself", id);
    }
    return gone;
}

#else  /* the path is not compiled in */

bool panel_plug_mqtt_available(void) { return false; }
const char *panel_plug_mqtt_filter(void) { return ""; }

void panel_plug_mqtt_bind(const char *device_id, panel_plug_mqtt_say_t say, void *ctx)
{
    (void) device_id; (void) say; (void) ctx;
}

bool panel_plug_mqtt_data(const char *topic, int topic_len,
                          const char *data, int data_len,
                          int offset, int total)
{
    (void) topic; (void) topic_len; (void) data; (void) data_len;
    (void) offset; (void) total;
    return false;
}

void panel_plug_mqtt_reset(const char *why) { (void) why; }

bool panel_plug_mqtt_arriving(char *id, size_t idn, uint32_t *written,
                              uint32_t *total)
{
    (void) id; (void) idn; (void) written; (void) total;
    return false;           /* nothing can be arriving with no receiver to take it */
}

bool panel_plug_mqtt_remove(const char *id, char *why, size_t whyn)
{
    return panel_plugfs_remove(id, why, whyn);
}

#endif

/* Storage is in every image, so these answer in every image. @req PLG-107 */
size_t panel_plug_mqtt_list(panel_plug_mqtt_entry_t *out, size_t max)
{
    return panel_plugfs_list(out, max);
}

bool panel_plug_mqtt_find(const char *id, panel_plug_mqtt_entry_t *out)
{
    return panel_plugfs_find(id, out);
}
