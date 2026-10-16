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

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "panel.h"
#include "panel_ota_mqtt.h"
#include "plug.h"
#include "plug_request.h"       /* plug_request_id_ok() - one rule, both directions */
#include "plug_requires.h"
#include "ctrl_channel.h"     /* ctrl_caps(): what this panel announces */
#include "panel_plug_install.h"
#include "panel_plugfs.h"
#include "pluginfs.h"

static const char *TAG = "plugmqtt";

/* A begin header ("id", "size", "sha256", "version"), optionally extended
 * with "requires" (an array of plugin id strings - @req PLG-47) and "set"
 * (an array of sibling {id,size,sha256,version} members admitted together
 * with this one, same @req), or an end verb.
 *
 * PLUGINFS_MAX_ENTRIES (8) bounds both arrays - PLUG_MQTT_SET_MAX below,
 * the same ceiling pluginfs_write_begin_set() itself enforces, since a set
 * can never hold more members than PluginFS could ever admit. Worst case:
 * 7 "requires" ids (~19 bytes each quoted-with-comma) plus 7 "set" members
 * (~150 bytes each: a 15-character id, a 64-character sha256, a
 * 15-character version, a size, and the surrounding punctuation - the same
 * per-field arithmetic the original 160-byte single-header estimate below
 * used) is roughly 1050 + 133 bytes, plus the primary member's own ~160 and
 * object/key overhead - call it 1400 worst case; 2048 leaves the same kind
 * of margin the original 192-over-~160 single-begin estimate did. A plain
 * begin/end with neither field (every message before PLG-47, and most
 * after it) is nowhere near this bound - the original ~160-byte estimate
 * for those is unchanged. */
#define HEADER_MAX 2048

/* PLUGINFS_MAX_ENTRIES - 1: a set's own primary member always occupies one
 * slot, so at most this many more (siblings in "set", or names in
 * "requires") can ever matter - pluginfs_write_begin_set() would refuse a
 * larger set anyway. One shared ceiling, not two magic numbers that could
 * drift apart. */
#define PLUG_MQTT_SET_MAX      (PLUGINFS_MAX_ENTRIES - 1)
#define PLUG_MQTT_REQUIRES_MAX (PLUGINFS_MAX_ENTRIES - 1)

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
    uint8_t  pre[4];
    int      pren;
    bool     placed;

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

/* Validates a begin header's "id"/"size"/"sha256"/"version" fields.
 * On success, returns NULL with id_out, size_out, want and version all
 * filled (version falls back to "1" if the header names none); on
 * refusal, returns why, touching none of the outputs. */
static const char *parse_begin_header(const cJSON *j, const char **id_out,
                                       uint32_t *size_out, uint8_t want[32],
                                       char *version, size_t version_len)
{
    const cJSON *jid   = cJSON_GetObjectItem(j, "id");
    const cJSON *jsize = cJSON_GetObjectItem(j, "size");
    const cJSON *jsha  = cJSON_GetObjectItem(j, "sha256");
    const cJSON *jver  = cJSON_GetObjectItem(j, "version");

    if (!plug_request_id_ok(cJSON_IsString(jid) ? jid->valuestring : NULL)) {
        /* Charset as well as length, since @req PLG-78: this id is not only
         * stored, it is now rendered. A screen that lists what this board
         * holds splices it into a LumiLang document and into its own state JSON
         * with a bare %s, and ctrl_channel.c has been escaping it for
         * @@PLUGLIST since PLG-49 precisely because nothing validated it here.
         * One `"` in a begin header was enough to make that whole document
         * unparseable - not the row, the document. Refused at the receiver
         * rather than escaped at each of the places that read it, because an
         * id that cannot be written down is not an id, and this is the one
         * place one enters the device. plug_request.c owns the rule; both
         * directions of the same subject now answer it the same way. */
        return "the header names no plugin id, or one too long or too strange "
               "to store (A-Z a-z 0-9 . _ - only)";
    }
    if (!cJSON_IsNumber(jsize) || jsize->valuedouble <= 0) {
        return "the header names no size";
    }
    if (!cJSON_IsString(jsha) || !panel_ota_mqtt_hex32(jsha->valuestring, want)) {
        return "the header names no sha256, or not 64 hex characters of one";
    }
    *id_out = jid->valuestring;
    *size_out = (uint32_t) jsize->valuedouble;
    snprintf(version, version_len, "%s", cJSON_IsString(jver) ? jver->valuestring : "1");
    return NULL;
}

/* The first capability the begin header's optional "caps" (an array of names) lists and this panel's
 * announce lacks, into `missing`; false when there is one, or "caps" is not an array of short names.
 * @req PLG-103 */
static bool caps_announced(const cJSON *header, char *missing, size_t room)
{
    const cJSON *wanted = cJSON_GetObjectItem(header, "caps");
    const char *announced = ctrl_caps();
    if (wanted == NULL) return true;
    if (!cJSON_IsArray(wanted)) {
        snprintf(missing, room, "(caps is not an array)");
        return false;
    }
    const cJSON *cap;
    cJSON_ArrayForEach(cap, wanted) {
        if (!cJSON_IsString(cap) || !plug_install_cap_announced(announced, cap->valuestring)) {
            snprintf(missing, room, "%s", cJSON_IsString(cap) ? cap->valuestring : "(not a name)");
            return false;
        }
    }
    return true;
}

/* Reads the begin header's optional "requires" (an array of plugin id
 * strings) and "set" (an array of sibling {id,size,sha256,version} members
 * to admit together with this one) - @req PLG-47. Both default to empty
 * (*n_req = 0, *n_set = 0). Returns NULL and fills the out arrays on
 * success; on a bad shape, returns why. Reuses parse_begin_header() for
 * each "set" element - a sibling member's shape is exactly a begin header's
 * own four core fields, so this does not restate that validation. */
static const char *parse_extras(const cJSON *j,
                                 char reqs[][PLUGINFS_PLUGIN_ID_LEN], int *n_req,
                                 char set_ids[][PLUGINFS_PLUGIN_ID_LEN],
                                 uint32_t set_sizes[], uint8_t set_sha[][32],
                                 char set_versions[][PLUGINFS_VERSION_LEN], int *n_set)
{
    *n_req = 0;
    *n_set = 0;

    const cJSON *jreq = cJSON_GetObjectItem(j, "requires");
    if (jreq != NULL) {
        if (!cJSON_IsArray(jreq)) {
            return "\"requires\" is not an array";
        }
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, jreq) {
            if (*n_req >= PLUG_MQTT_REQUIRES_MAX) {
                return "\"requires\" names more plugins than a single push can declare";
            }
            if (!cJSON_IsString(item) || item->valuestring[0] == '\0'
                || strlen(item->valuestring) >= PLUGINFS_PLUGIN_ID_LEN) {
                return "\"requires\" names something that is not a plugin id";
            }
            snprintf(reqs[*n_req], PLUGINFS_PLUGIN_ID_LEN, "%s", item->valuestring);
            (*n_req)++;
        }
    }

    const cJSON *jset = cJSON_GetObjectItem(j, "set");
    if (jset != NULL) {
        if (!cJSON_IsArray(jset)) {
            return "\"set\" is not an array";
        }
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, jset) {
            if (*n_set >= PLUG_MQTT_SET_MAX) {
                return "\"set\" names more sibling members than a single push can admit at once";
            }
            const char *mid = NULL;
            uint32_t msize = 0;
            uint8_t mwant[32];
            char mver[PLUGINFS_VERSION_LEN];
            const char *why = parse_begin_header(item, &mid, &msize, mwant, mver, sizeof(mver));
            if (why) {
                return why;
            }
            snprintf(set_ids[*n_set], PLUGINFS_PLUGIN_ID_LEN, "%s", mid);
            set_sizes[*n_set] = msize;
            memcpy(set_sha[*n_set], mwant, 32);
            snprintf(set_versions[*n_set], PLUGINFS_VERSION_LEN, "%s", mver);
            (*n_set)++;
        }
    }
    return NULL;
}

/* The plug_requires_in_image_fn this file wires in: "present in the running
 * image's linked set" is plug_find() != NULL for a real board. Kept as its
 * own named function (not an inline lambda - C has none) so it reads at the
 * call site as what it is, not as a cast. @req PLG-47 */
static bool in_running_image(const char *plugin_id)
{
    return plug_find(plugin_id) != NULL;
}

/* Parses "requires"/"set" and checks every requires entry, before any reservation, saying why on refusal. @req PLG-47 */
static bool parse_and_check_requires(const cJSON *j, const char *id,
                                      char reqs[][PLUGINFS_PLUGIN_ID_LEN], int *n_req,
                                      char set_ids[][PLUGINFS_PLUGIN_ID_LEN],
                                      uint32_t set_sizes[], uint8_t set_sha[][32],
                                      char set_versions[][PLUGINFS_VERSION_LEN], int *n_set)
{
    const char *why = parse_extras(j, reqs, n_req, set_ids, set_sizes, set_sha, set_versions, n_set);
    if (why) {
        say("refused: %s", why);
        return false;
    }
    int bad = plug_requires_first_unsatisfied(panel_plugfs_fs(), in_running_image, reqs, *n_req, id, set_ids, *n_set);
    if (bad >= 0) {
        say("refused: requires '%s', which is not present in this "
            "image's linked set, not already installed on this "
            "device, and not part of this same push", reqs[bad]);
        return false;
    }
    return true;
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
 * true with `*out_wh` set, exactly as if the caller had made the pluginfs
 * call directly. */
static bool open_write_session(const char *id, const char *filename, uint32_t size,
                                const char *version, const uint8_t want[32], int n_set,
                                const char set_ids[][PLUGINFS_PLUGIN_ID_LEN],
                                const uint32_t set_sizes[], const uint8_t set_sha[][32],
                                const char set_versions[][PLUGINFS_VERSION_LEN],
                                pluginfs_write_handle_t **out_wh)
{
    pluginfs_t *fs = panel_plugfs_fs();
    pluginfs_err_t rc;
    if (n_set > 0) {
        /* Resolving requires named more than one plugin to install as a
         * unit - place the whole set atomically before any member (this
         * one included) may stream a byte. @req PLG-47 */
        pluginfs_set_member_t members[1 + PLUG_MQTT_SET_MAX];
        char siblings_filenames[PLUG_MQTT_SET_MAX][PLUGINFS_FILENAME_LEN];
        members[0] = (pluginfs_set_member_t){ id, filename, size, version, want };
        for (int i = 0; i < n_set; i++) {
            int fn = snprintf(siblings_filenames[i], sizeof(siblings_filenames[i]), "%s.wasm", set_ids[i]);
            if (fn < 0 || (size_t) fn >= sizeof(siblings_filenames[i])) {
                say("refused: set member '%s' has an id too long for a file name", set_ids[i]);
                return false;
            }
            members[1 + i] = (pluginfs_set_member_t){
                set_ids[i], siblings_filenames[i], set_sizes[i], set_versions[i], set_sha[i],
            };
        }
        rc = pluginfs_write_begin_set(fs, members, (size_t)(1 + n_set), NULL, NULL);
        if (rc != PLUGINFS_OK) {
            say("refused: the %d-member set (including '%s') would not all "
                "fit even after defrag (%s)", 1 + n_set, id, panel_plugfs_error_name(rc));
            return false;
        }
        rc = pluginfs_write_resume(fs, id, want, out_wh);
    } else if (pluginfs_find_reserved(fs, id) != NULL) {
        /* A sibling reservation from an earlier set-admission begin -
         * resume it rather than reserving fresh space a second time, which
         * would leave two dirty entries for the same id. @req PLG-47 */
        rc = pluginfs_write_resume(fs, id, want, out_wh);
    } else {
        rc = pluginfs_write_begin(fs, id, filename, size, version, want, NULL, NULL, out_wh);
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

    cJSON *j = cJSON_Parse(json);
    if (!j) {
        say("refused: the header is not JSON");
        return;
    }

    const char *id = NULL;
    uint32_t size = 0;
    uint8_t want[32];
    char version[PLUGINFS_VERSION_LEN];
    const char *why = parse_begin_header(j, &id, &size, want, version, sizeof(version));
    if (why) {
        say("refused: %s", why);
        cJSON_Delete(j);
        return;
    }
    /* @req PLG-47 - "requires"/"set" are both optional; a begin with
     * neither is exactly today's PLG-46 shape, refused or accepted exactly
     * as before. */
    char     reqs[PLUG_MQTT_REQUIRES_MAX][PLUGINFS_PLUGIN_ID_LEN];
    int      n_req = 0;
    char     set_ids[PLUG_MQTT_SET_MAX][PLUGINFS_PLUGIN_ID_LEN];
    uint32_t set_sizes[PLUG_MQTT_SET_MAX];
    uint8_t  set_sha[PLUG_MQTT_SET_MAX][32];
    char     set_versions[PLUG_MQTT_SET_MAX][PLUGINFS_VERSION_LEN];
    int      n_set = 0;
    if (!parse_and_check_requires(j, id, reqs, &n_req, set_ids, set_sizes, set_sha, set_versions, &n_set)) {
        cJSON_Delete(j);
        return;
    }

    char missing[24];
    if (!caps_announced(j, missing, sizeof missing)) {
        say("refused: '%s' needs the capability '%s', which this panel does not announce", id, missing);
        cJSON_Delete(j);
        return;
    }

    /* A python app (PLG-103) is a document; anything else is a module. */
    const cJSON *kind = cJSON_GetObjectItem(j, "kind");
    bool document = cJSON_IsString(kind) && !strcmp(kind->valuestring, "python");
    char filename[PLUGINFS_FILENAME_LEN];
    snprintf(filename, sizeof(filename), document ? "%s.json" : "%s.wasm", id);

    pluginfs_write_handle_t *wh = NULL;
    if (!open_write_session(id, filename, size, version, want, n_set, set_ids,
                             set_sizes, set_sha, set_versions, &wh)) {
        cJSON_Delete(j);
        return;
    }

    snprintf(s.plugin_id, sizeof(s.plugin_id), "%s", id);
    s.touched_us = now;
    s.complained_us = 0;
    s.pren = 0;
    s.placed = false;

    say("begin: %u bytes -> pluginfs '%s', version %s",
        (unsigned) size, s.plugin_id, version);
    cJSON_Delete(j);
}

static void do_data(const char *d, int n, int off, int total)
{
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs == NULL || !fs->busy) {
        complain("no transfer open - publish dn/plug/begin first");
        return;
    }
    s.touched_us = esp_timer_get_time();

    if (total < 4) {
        say("refused: a data message of %d bytes carries no offset", total);
        drop_active();
        return;
    }

    if (off == 0) {
        s.pren = 0;
        s.placed = false;
    }
    uint32_t at;
    if (!panel_ota_mqtt_read_prefix(s.pre, &s.pren, &d, &n, &at)) {
        return;                 /* still assembling the prefix; more to come */
    }
    if (!s.placed) {
        if (at != fs->session.written) {
            say("refused: chunk declares offset %u, expected %u",
                (unsigned) at, (unsigned) fs->session.written);
            drop_active();
            return;
        }
        s.placed = true;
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

    cJSON *j = cJSON_Parse(json);
    if (!j) {
        say("refused: the remove body is not JSON");
        return;
    }
    const cJSON *jid = cJSON_GetObjectItem(j, "id");
    if (!cJSON_IsString(jid) || jid->valuestring[0] == '\0'
        || strlen(jid->valuestring) >= PLUGINFS_PLUGIN_ID_LEN) {
        say("refused: the remove body names no plugin id, or one too long to store");
        cJSON_Delete(j);
        return;
    }
    char id[PLUGINFS_PLUGIN_ID_LEN];
    snprintf(id, sizeof(id), "%s", jid->valuestring);
    cJSON_Delete(j);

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
static int match_verb(const char *verb, int vn)
{
    if (vn == 5 && !memcmp(verb, "begin", 5))  { return ST_BEGIN; }
    if (vn == 4 && !memcmp(verb, "data", 4))   { return ST_DATA; }
    if (vn == 3 && !memcmp(verb, "end", 3))    { return ST_END; }
    if (vn == 6 && !memcmp(verb, "remove", 6)) { return ST_REMOVE; }
    return ST_NONE;
}

static const char *verb_name(int stream)
{
    switch (stream) {
    case ST_BEGIN:  return "begin";
    case ST_END:    return "end";
    case ST_REMOVE: return "remove";
    default:        return "?";
    }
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
        s.stream = ST_NONE;
        if (!topic || topic_len <= (int) s.basen
            || memcmp(topic, s.base, s.basen)) {
            return false;
        }
        s.stream = match_verb(topic + s.basen, topic_len - (int) s.basen);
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
