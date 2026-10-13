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
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "panel.h"
#include "panel_ota_mqtt.h"
#include "plug.h"
#include "plug_request.h"       /* plug_request_id_ok() - one rule, both directions */
#include "plug_requires.h"
#include "ctrl_channel.h"     /* ctrl_caps(): what this panel announces */
#include "pluginfs.h"
#include "pluginfs_esp.h"
#include "pluginfs_esp_digest.h"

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

    /* PluginFS, mounted once at bind() against the real backend. lumis_ready
     * is false on a target with no `storage` partition (PLG-44) - every
     * begin is then refused, by name, rather than this file dereferencing
     * an unmounted fs. True of every espsim QEMU boot before LAB-15 (issue
     * #412); QEMU has had a real `storage` partition of its own since.
     *
     * Whether a transfer is in flight is fs.busy itself, not a second flag -
     * PluginFS's own single-writer precondition (pluginfs.h) already refuses
     * a second write_begin() with PLUGINFS_ERR_BUSY, and the one write
     * session a mounted pluginfs_t ever holds open is always
     * &fs.session, so tracking a duplicate "active"/handle pair here would
     * only be able to disagree with the thing it mirrors. */
    bool               lumis_ready;
    pluginfs_t         fs;
    pluginfs_backend_t dev;

    /* Taken around every touch of `fs`: panel_plug_mqtt_list() (@req PLG-49)
     * is a different task's own read of it, and panel_plug_mqtt_data()
     * takes the same lock around its own dispatch to begin/data/end/remove
     * - those four run serialized against each other on the MQTT client's
     * own callback, but that says nothing about a concurrent reader on
     * another task, which is exactly what PLG-49 added. See
     * panel_plug_mqtt.h's header. */
    SemaphoreHandle_t  lock;

    /* The buffer currently backing a plugin's runtime override, one per id
     * that has ever been reload()ed - plug_api_t.reload's own contract
     * ("on ESP_OK the callee now owns bytes and it must outlive the
     * override") means this file cannot free a buffer the instant it hands
     * it over, only when that id's override is superseded or dropped.
     * Bounded by PLUGINFS_MAX_ENTRIES for the same reason every other array
     * in this file is: PluginFS can never hold more ids than that. @req
     * PLG-50 */
    struct {
        char     id[PLUGINFS_PLUGIN_ID_LEN];
        uint8_t *buf;
        uint32_t len;
    } loaded[PLUGINFS_MAX_ENTRIES];
    int n_loaded;

    /* The stored app on screen and the flash mapping it runs from. Its id,
     * and every app that could be hosting it, are pinned while this is set -
     * see pinned(). @req PLG-49 */
    char     open_id[PLUGINFS_PLUGIN_ID_LEN];
    uint32_t open_map;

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

static const char *pfs_err_name(pluginfs_err_t rc)
{
    switch (rc) {
    case PLUGINFS_OK:                return "ok";
    case PLUGINFS_ERR_NOSPACE:       return "no room, even after defrag";
    case PLUGINFS_ERR_IO:            return "a flash erase/write/read failed";
    case PLUGINFS_ERR_CORRUPT:       return "the digest did not match";
    case PLUGINFS_ERR_NOTFOUND:      return "no such plugin id";
    case PLUGINFS_ERR_INVALID:       return "invalid argument, or out of sequence";
    case PLUGINFS_ERR_NOMEM:         return "the manifest is full";
    case PLUGINFS_ERR_TABLE_CORRUPT: return "the table has no valid page";
    case PLUGINFS_ERR_BUSY:          return "a write session is already open";
    case PLUGINFS_ERR_PINNED:        return "in use by the stored app open on the panel - close that app first";
    default:                         return "unknown pluginfs error";
    }
}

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

/* Gives up whatever write session PluginFS currently has open, if any.
 * Safe to call whether or not one is: lumis_ready false means fs was never
 * mounted (its `busy` reads false, the zeroed default), and
 * pluginfs_write_abort() itself is a harmless no-op (PLUGINFS_ERR_INVALID)
 * against a handle that is not the one open session. */
static void drop_active(void)
{
    if (s.lumis_ready) {
        pluginfs_write_abort(&s.fs, &s.fs.session);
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
        char quoted[24];
        if (!cJSON_IsString(cap) || snprintf(quoted, sizeof quoted, "\"%s\"", cap->valuestring) >= (int) sizeof quoted
            || !announced || !strstr(announced, quoted)) {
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

/* Parses the begin header's "requires"/"set" extras and checks every
 * requires entry is satisfied - both of PLG-47's own gates, together,
 * entirely before any reservation: a begin that fails either never touches
 * pluginfs, so neither refusal is ever confused with a fit failure. Says
 * why itself (a bad shape and an unsatisfied dependency are different
 * reasons) and returns false on refusal; on success fills the out
 * arrays/counts and returns true. The dependency decision itself
 * (plug_requires_first_unsatisfied()) is portable, host-tested logic - see
 * plug_requires.h; this function is the one glass-only piece around it
 * (the real fs, the real image - s.lumis_ready is already known true whenever
 * do_begin() calls this). Pulled out of do_begin() alongside
 * open_write_session() below for the same reason: this parsing/dependency
 * pass, not the pluginfs-call decision after it, is the other half of what
 * made that function long (complexcheck.py's gate). @req PLG-47 */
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
    int bad = plug_requires_first_unsatisfied(&s.fs, in_running_image, reqs, *n_req, id, set_ids, *n_set);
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
        rc = pluginfs_write_begin_set(&s.fs, members, (size_t)(1 + n_set), NULL, NULL);
        if (rc != PLUGINFS_OK) {
            say("refused: the %d-member set (including '%s') would not all "
                "fit even after defrag (%s)", 1 + n_set, id, pfs_err_name(rc));
            return false;
        }
        rc = pluginfs_write_resume(&s.fs, id, want, out_wh);
    } else if (pluginfs_find_reserved(&s.fs, id) != NULL) {
        /* A sibling reservation from an earlier set-admission begin -
         * resume it rather than reserving fresh space a second time, which
         * would leave two dirty entries for the same id. @req PLG-47 */
        rc = pluginfs_write_resume(&s.fs, id, want, out_wh);
    } else {
        rc = pluginfs_write_begin(&s.fs, id, filename, size, version, want, NULL, NULL, out_wh);
    }
    if (rc != PLUGINFS_OK) {
        say("refused: pluginfs would not open a write session for '%s' (%s)",
            id, pfs_err_name(rc));
        return false;
    }
    return true;
}

/* ------------------------------------------------ stored apps @req PLG-49 */

/* The lent id, and any set app with reload(): the host is chosen by plug.c
 * after take_stored() returns, so this file cannot name it without a race,
 * and replacing a host's bytes replaces the stored app it runs. */
static bool pinned(const char *id)
{
    if (s.open_id[0] == '\0') {
        return false;
    }
    const plug_entry_t *p = plug_find(id);
    return !strncmp(s.open_id, id, sizeof(s.open_id))
        || (p != NULL && p->api != NULL && p->api->reload != NULL);
}

/* pluginfs_halt_entry_fn: PluginFS refuses to move, replace or remove a
 * pinned id. Called from inside a PluginFS call, so s.lock is already held. */
static bool unpinned(void *ctx, const char *plugin_id)
{
    (void) ctx;
    return !pinned(plugin_id);
}

/* Registered by bind() only once storage is mounted and s.lock exists. */
static const uint8_t *take_stored(const char *id, size_t *len, char *why, size_t whyn)
{
    xSemaphoreTake(s.lock, portMAX_DELAY);
    const uint8_t *bytes = NULL;
    int cost = 0;
    const struct plugstore_entry *e = pluginfs_find(&s.fs, id);
    if (e == NULL) {
        snprintf(why, whyn, "not on this board's storage");
    } else if (s.fs.busy) {
        snprintf(why, whyn, "a push is in progress");
    } else {
        size_t before = esp_get_free_heap_size();
        bytes = pluginfs_esp_map(&s.dev, e->start_block, e->length, &s.open_map);
        cost = (int) before - (int) esp_get_free_heap_size();
        if (bytes == NULL) {
            snprintf(why, whyn, "its blocks could not be mapped");
        } else {
            snprintf(s.open_id, sizeof(s.open_id), "%s", id);
            *len = e->length;
        }
    }
    xSemaphoreGive(s.lock);
    if (bytes != NULL) {
        printf("@@STORED {\"id\":\"%s\",\"len\":%u,\"map_heap\":%d}\n", id,
               (unsigned) *len, cost);
    }
    return bytes;
}

/* The index in s.loaded of `id`'s PLG-50 override, or -1. */
static int find_loaded(const char *id)
{
    for (int i = 0; i < s.n_loaded; i++) {
        if (!strncmp(s.loaded[i].id, id, PLUGINFS_PLUGIN_ID_LEN)) {
            return i;
        }
    }
    return -1;
}

/* The host gets back what it ran before the loan - a live PLG-50 override
 * for its own id, else its linked bytes - and only then is the mapping
 * dropped, since reload() waits out any call still reading it. The lock is
 * held across reload() because it is what keeps the override buffer alive. */
static void give_stored(const plug_entry_t *host)
{
    xSemaphoreTake(s.lock, portMAX_DELAY);
    if (host != NULL && host->api->reload != NULL) {
        int i = find_loaded(host->id);
        host->api->reload(i < 0 ? NULL : s.loaded[i].buf, i < 0 ? 0 : s.loaded[i].len);
    }
    if (s.open_id[0] != '\0') {
        pluginfs_esp_unmap(s.open_map);
        s.open_id[0] = '\0';
    }
    xSemaphoreGive(s.lock);
}

static const plug_store_t STORE = { take_stored, give_stored };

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
    if (!s.lumis_ready) {
        say("refused: no persistent plugin storage on this target (no "
            "`storage` partition on this build)");
        return;
    }

    if (s.fs.busy) {
        if (now - s.touched_us < PANEL_MQTT_STALE_US) {
            say("refused: a push for '%s' is already running (%u/%u bytes) - "
                "send dn/plug/end with `abort` first",
                s.plugin_id, (unsigned) s.fs.session.written,
                (unsigned) s.fs.session.total_length);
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
    if (!s.fs.busy) {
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
        if (at != s.fs.session.written) {
            say("refused: chunk declares offset %u, expected %u",
                (unsigned) at, (unsigned) s.fs.session.written);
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
        pluginfs_err_t rc = pluginfs_write_chunk(&s.fs, &s.fs.session, d, (uint32_t) n);
        if (rc != PLUGINFS_OK) {
            say("refused: pluginfs write failed at %u (%s)",
                (unsigned) s.fs.session.written, pfs_err_name(rc));
            drop_active();
        }
    }
}

/* Frees and forgets whatever buffer `id` was last loaded from, if any - the
 * counterpart to set_loaded() below. Used both when a reload() call itself
 * refuses (this file, not the callee, still owns that buffer - see
 * plug.h's own ownership contract) and when an id's override is dropped
 * outright (PLG-48's remove, or a superseded push). @req PLG-50 */
static void drop_loaded(const char *id)
{
    int i = find_loaded(id);
    if (i >= 0) {
        free(s.loaded[i].buf);
        s.loaded[i] = s.loaded[s.n_loaded - 1];
        s.n_loaded--;
    }
}

/* Records that `id`'s override now runs out of `buf` (already owned by
 * whichever plugin's reload() just accepted it), freeing whatever buffer
 * that id's own previous override held. This is the bound that keeps the
 * same id pushed repeatedly from leaking one buffer's worth of RAM per
 * push - plug_api_t.reload never frees the bytes it was handed, by design
 * (wasm_host_module()'s own "nothing is owned" note), so somebody has to.
 * @req PLG-50 */
static void set_loaded(const char *id, uint8_t *buf, uint32_t len)
{
    int i = find_loaded(id);
    if (i >= 0) {
        free(s.loaded[i].buf);
        s.loaded[i].buf = buf;
        s.loaded[i].len = len;
        return;
    }
    if (s.n_loaded >= PLUGINFS_MAX_ENTRIES) {
        /* Cannot happen: PluginFS itself never holds more ids than this,
         * and this table gains at most one entry per id PluginFS admits.
         * Free rather than leak if that invariant is ever wrong. */
        free(buf);
        return;
    }
    snprintf(s.loaded[s.n_loaded].id, sizeof(s.loaded[s.n_loaded].id), "%s", id);
    s.loaded[s.n_loaded].buf = buf;
    s.loaded[s.n_loaded].len = len;
    s.n_loaded++;
}

static void do_end(const char *verb)
{
    if (!s.fs.busy) {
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
    uint32_t declared = s.fs.session.total_length;
    /* pluginfs_write_end() closes the session itself on every path -
     * success, a short write, a digest mismatch - so unlike do_data()'s
     * failures, nothing here calls drop_active() after this line. */
    pluginfs_err_t rc = pluginfs_write_end(&s.fs, &s.fs.session);
    if (rc != PLUGINFS_OK) {
        say("refused: pluginfs would not finalize '%s' (%s)", id, pfs_err_name(rc));
        return;
    }

    const plug_entry_t *p = plug_find(id);
    if (p == NULL) {
        say("installed: '%s' (%u bytes) written to pluginfs - not part of "
            "this image's linked set, so no origin override to record",
            id, (unsigned) declared);
        return;
    }

    const struct plugstore_entry *e = pluginfs_find(&s.fs, id);
    plug_mark_pushed(p, e ? e->sha256 : NULL, e ? sizeof(e->sha256) : 0);
    panel_ota_hold(true);

    /* @req PLG-50 - the loader. Every id in the linked set now has an
     * origin override recorded regardless; whether it also actually runs
     * depends on whether this specific plugin published a reload() at all
     * (one plugin does today - plug.h's own comment on why). Reading
     * the bytes straight back out of the write this call just finalized,
     * rather than trusting `s.text`/a leftover pointer, is what lets this
     * block not care whether the push that got here was a plain begin or
     * a PLG-47 set admission. */
    if (p->api != NULL && p->api->reload != NULL && e != NULL && e->length > 0) {
        uint8_t *buf = malloc(e->length);
        if (buf != NULL && pluginfs_read(&s.fs, id, buf, e->length) == PLUGINFS_OK
            && p->api->reload(buf, e->length) == ESP_OK) {
            set_loaded(id, buf, e->length);
            say("loaded: '%s' (%u bytes) is now running the pushed bytes",
                id, (unsigned) declared);
            return;
        }
        /* reload() refused (or the read that fed it did): plug.h's own
         * ownership contract says the callee kept nothing, so this file
         * still owns `buf` and must free it - drop_loaded() would find
         * nothing here since set_loaded() was never reached. */
        free(buf);
    }
    say("installed: '%s' (%u bytes) is now recorded as running pushed "
        "bytes; the OTA watch is held while any override is live",
        id, (unsigned) declared);
}

/* dn/plug/remove: `{"id":"..."}`, no size/sha256/version - there is nothing
 * to stream, just an id already on this board's persistent storage to drop.
 * @req PLG-48
 *
 * Gated the same way do_begin() is (approval, lumis_ready) rather than loosely:
 * a board that will not accept unsigned code over this broker should not
 * take destructive instructions over it either, and one trust boundary is
 * easier to reason about than two. Refused while a push is in flight
 * (s.fs.busy) instead of racing it - PluginFS's own single-writer
 * precondition would refuse the mutation anyway, but refusing here says
 * why in the same sentence a begin/data/end refusal would. */
/* The removal itself, with no opinion about who asked for it - shared by the
 * dn/plug/remove verb below and by panel_plug_mqtt_remove(), which is the same
 * act reached from the panel's own screen instead of from the broker
 * (@req PLG-77). Both callers hold s.lock.
 *
 * Returns true when the id is gone. On false, `why` says which of PluginFS's
 * preconditions was not met - and they are preconditions rather than policy:
 * no storage mounted, a writer already open (PluginFS has exactly one), or
 * pluginfs_remove()'s own refusal, which is where "no such id" lands. Whether
 * the *asker* may ask is decided by each caller, because the answer differs -
 * see do_remove() for the broker's gate and panel_plug_mqtt_remove() for why a
 * finger on the glass does not share it. */
static bool remove_id(const char *id, char *why, size_t whyn)
{
    if (!s.lumis_ready) {
        snprintf(why, whyn, "no persistent plugin storage on this target");
        return false;
    }
    if (s.fs.busy) {
        snprintf(why, whyn, "a push is in progress - finish it or abort it first");
        return false;
    }
    pluginfs_err_t rc = pluginfs_remove(&s.fs, id);
    if (rc != PLUGINFS_OK) {
        snprintf(why, whyn, "pluginfs would not remove '%s' (%s)", id, pfs_err_name(rc));
        return false;
    }

    /* If this id was the runtime override of a plugin that publishes
     * reload(), put that plugin back on its own linked-in bytes -
     * reload(NULL, 0) is wasm_host_module()'s "NULL puts that module back".
     * The override runs a heap copy, so the removal above did not pull
     * bytes from under it. Best-effort: a refusal leaves the plugin on what
     * it already loaded until its own next stop(). @req PLG-50 */
    const plug_entry_t *p = plug_find(id);
    if (p != NULL && p->api != NULL && p->api->reload != NULL) {
        if (p->api->reload(NULL, 0) == ESP_OK) {
            drop_loaded(id);
        }
    }
    return true;
}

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
    if (!remove_id(id, why, sizeof(why))) {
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

    uint32_t total_blocks = 0;
    if (!pluginfs_esp_backend(&s.dev, &total_blocks)) {
        ESP_LOGW(TAG, "plugin push over MQTT listens on %s but refuses "
                      "every upload: this target has no `storage` partition",
                 s.filter);
        return;
    }

    pluginfs_err_t rc = pluginfs_mount(&s.fs, &s.dev, total_blocks,
                                        PLUGINFS_RESERVE_PCT_DEFAULT,
                                        pluginfs_esp_psa_digest_ops());
    if (rc == PLUGINFS_ERR_TABLE_CORRUPT) {
        /* No valid table page - a genuinely fresh partition, never
         * formatted. pluginfs_mount() deliberately does not do this on its
         * own (pluginfs.h); this bind() is the one caller-side policy that
         * says "format once, on first use". */
        rc = pluginfs_format(&s.dev, total_blocks);
        if (rc == PLUGINFS_OK) {
            rc = pluginfs_mount(&s.fs, &s.dev, total_blocks,
                                 PLUGINFS_RESERVE_PCT_DEFAULT,
                                 pluginfs_esp_psa_digest_ops());
        }
    }
    if (rc != PLUGINFS_OK) {
        ESP_LOGW(TAG, "pluginfs mount failed (%s); plugin push over mqtt "
                      "subscribes on %s but will refuse every begin",
                 pfs_err_name(rc), s.filter);
        return;
    }
    s.lumis_ready = true;
    pluginfs_set_halt_entry_hook(&s.fs, unpinned, NULL);
    ESP_LOGW(TAG, "plugin push over MQTT enabled on %s, %u blocks "
                  "(%u free). This board is %s",
             s.filter, (unsigned) total_blocks,
             (unsigned) pluginfs_free_blocks(&s.fs), panel_ota_mqtt_approval());

    /* Created only once lumis_ready is true: panel_plug_mqtt_list() below
     * checks lumis_ready first and never touches s.lock when it is false, so
     * a target with no storage partition never needs one. @req PLG-49 */
    s.lock = xSemaphoreCreateMutex();
    plug_set_store(&STORE);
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

/* Runs `fn` (do_data(), or handle_text_verb() for begin/end/remove) with
 * s.lock held, so every touch of `fs` this file's MQTT-task side makes is
 * serialized against panel_plug_mqtt_list()'s own cross-task read of it
 * (@req PLG-49) - a lock only one side ever takes serializes nothing. NULL
 * exactly when lumis_ready is false (bind()'s own order), the same case `fn`
 * already refuses fs work in on its own, so skipping the take/give then is
 * not a second check of the same thing - there is nothing to protect yet. */
static void dispatch_locked(void (*fn)(const char *, int, int, int),
                             const char *data, int data_len, int offset, int total)
{
    if (s.lock) { xSemaphoreTake(s.lock, portMAX_DELAY); }
    fn(data, data_len, offset, total);
    if (s.lock) { xSemaphoreGive(s.lock); }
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
    if (s.fs.busy) {
        drop_active();
        say("aborted: %s", why ? why : "the link went away");
    }
    drop_text();
    s.stream = ST_NONE;
}

size_t panel_plug_mqtt_list(panel_plug_mqtt_entry_t *out, size_t max)
{
    if (!s.lumis_ready || s.lock == NULL) {
        return 0;
    }
    xSemaphoreTake(s.lock, portMAX_DELAY);
    size_t n = 0;
    for (uint32_t i = 0; i < s.fs.entry_count; i++) {
        const struct plugstore_entry *e = &s.fs.entries[i];
        if (!(e->flags & PLUGINFS_FLAG_OCCUPIED)) {
            continue;
        }
        if (n < max) {
            snprintf(out[n].id, sizeof(out[n].id), "%s", e->plugin_id);
            snprintf(out[n].version, sizeof(out[n].version), "%s", e->version);
            out[n].length = e->length;
        }
        n++;
    }
    xSemaphoreGive(s.lock);
    return n;
}

bool panel_plug_mqtt_find(const char *id, panel_plug_mqtt_entry_t *out)
{
    if (!s.lumis_ready || s.lock == NULL || id == NULL) {
        return false;
    }
    xSemaphoreTake(s.lock, portMAX_DELAY);
    /* pluginfs_find() rather than a walk of the copy panel_plug_mqtt_list()
     * makes: the primitive is one layer down and already does this, and a
     * caller asking about one id should not pay for eight. Same lock, same
     * cross-task reason. @req PLG-77 */
    const struct plugstore_entry *e = pluginfs_find(&s.fs, id);
    if (e != NULL && out != NULL) {
        snprintf(out->id, sizeof(out->id), "%s", e->plugin_id);
        snprintf(out->version, sizeof(out->version), "%s", e->version);
        out->length = e->length;
    }
    xSemaphoreGive(s.lock);
    return e != NULL;
}

bool panel_plug_mqtt_arriving(char *id, size_t idn, uint32_t *written,
                              uint32_t *total)
{
    if (!s.lumis_ready || s.lock == NULL) {
        return false;
    }
    xSemaphoreTake(s.lock, portMAX_DELAY);
    bool open = s.fs.busy;
    if (open) {
        snprintf(id, idn, "%s", s.plugin_id);
        *written = s.fs.session.written;
        *total   = s.fs.session.total_length;
    }
    xSemaphoreGive(s.lock);
    return open;
}

bool panel_plug_mqtt_remove(const char *id, char *why, size_t whyn)
{
    if (id == NULL || id[0] == '\0' || strlen(id) >= PLUGINFS_PLUGIN_ID_LEN) {
        snprintf(why, whyn, "that is not a plugin id this board could hold");
        return false;
    }
    if (!s.lumis_ready || s.lock == NULL) {
        snprintf(why, whyn, "no persistent plugin storage on this target");
        return false;
    }
    xSemaphoreTake(s.lock, portMAX_DELAY);
    bool gone = remove_id(id, why, whyn);
    xSemaphoreGive(s.lock);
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

#include <stdio.h>          /* the stubs still have to say why, in a buffer */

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

size_t panel_plug_mqtt_list(panel_plug_mqtt_entry_t *out, size_t max)
{
    (void) out; (void) max;
    return 0;               /* every board with no receiver has nothing installed */
}

bool panel_plug_mqtt_arriving(char *id, size_t idn, uint32_t *written,
                              uint32_t *total)
{
    (void) id; (void) idn; (void) written; (void) total;
    return false;           /* nothing can be arriving with no receiver to take it */
}

bool panel_plug_mqtt_find(const char *id, panel_plug_mqtt_entry_t *out)
{
    (void) id; (void) out;
    return false;           /* and nothing is installed, for the same reason */
}

bool panel_plug_mqtt_remove(const char *id, char *why, size_t whyn)
{
    (void) id;
    snprintf(why, whyn, "this image carries no plugin storage");
    return false;
}

#endif
