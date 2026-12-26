/* @req PLG-107 - see panel_plug_install.h. */
#include "panel_plug_install.h"
#include "plug_bundle.h"

#include <stdio.h>
#include <string.h>

bool plug_install_kind_ok(const char *kind, bool sig_ok)
{
    (void) sig_ok;              /* a signed non-Python kind is a later change */
    return kind != NULL && !strcmp(kind, "python");
}

bool plug_install_local_kind_ok(const char *kind)
{
    return kind != NULL && (!strcmp(kind, "python") || !strcmp(kind, "document"));
}

bool plug_install_id_ok(const char *id)
{
    static const char CHARACTERS[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
    size_t length = id != NULL ? strlen(id) : 0;
    return length > 0 && length < PLUGINFS_PLUGIN_ID_LEN && strspn(id, CHARACTERS) == length;
}

bool plug_install_cap_announced(const char *announced, const char *name)
{
    char quoted[24];
    return announced != NULL && snprintf(quoted, sizeof quoted, "\"%s\"", name) < (int) sizeof quoted
        && strstr(announced, quoted) != NULL;
}

/* The first name of `caps` the panel does not announce, into `missing`; false when there is one. */
static bool caps_announced(const char *announced, const char *caps, char *missing, size_t room)
{
    while (caps != NULL && *caps != '\0') {
        const char *end = strchr(caps, ',');
        size_t length = end != NULL ? (size_t)(end - caps) : strlen(caps);
        char name[24];
        snprintf(name, sizeof name, "%.*s", (int) length, caps);
        if (length == 0 || length >= sizeof name || !plug_install_cap_announced(announced, name)) {
            snprintf(missing, room, "%.*s", (int) length, caps);
            return false;
        }
        caps = end != NULL ? end + 1 : caps + length;
    }
    return true;
}

typedef struct {
    const plug_install_ports_t *ports;
    uint8_t  digest_state[PLUGINFS_DIGEST_STATE_LEN];
    uint32_t bytes;
    uint32_t received;
    char     reason[120];
} install_job_t;

static void fail(install_job_t *job, const char *what)
{
    if (job->reason[0] == '\0') {
        snprintf(job->reason, sizeof job->reason, "%s", what);
    }
}

static bool take_piece(const void *data, size_t size, void *sink_context)
{
    install_job_t *job = sink_context;
    const plug_install_ports_t *ports = job->ports;
    if (job->reason[0] != '\0') {
        return false;
    }
    if (!PLUG_BUNDLE_OPENS && job->received == 0 && plug_bundle_is(data, size)) {   /* GUARD: no bundle reader */
        fail(job, PLUG_BUNDLE_OFF);
        return false;
    }
    if (size > job->bytes - job->received) {                                  /* GUARD: body longer than declared */
        fail(job, "the file is longer than the store declared");
        return false;
    }
    ports->lock(ports->context);
    pluginfs_err_t rc = pluginfs_write_chunk(ports->fs, &ports->fs->session, data, (uint32_t) size);
    ports->unlock(ports->context);
    if (rc != PLUGINFS_OK) {
        fail(job, "plugin storage refused a chunk");
        return false;
    }
    ports->fs->digest->update(job->digest_state, data, size);
    job->received += (uint32_t) size;
    return true;
}

/* Opens the one write session; false with the reason when storage is busy or refuses. */
static bool open_session(const plug_install_ports_t *ports, const plug_install_request_t *request,
                         const char *filename, const char *version, char *reason, size_t reason_size)
{
    ports->lock(ports->context);
    /* PluginFS has one write session: a second begin is BUSY, and the other writer's session is left alone. */
    pluginfs_write_handle_t *handle = NULL;       /* the session is ports->fs->session */
    pluginfs_err_t rc = pluginfs_write_begin(ports->fs, request->id, filename, request->bytes, version,
                                             request->local ? NULL : request->sha256, NULL, NULL, &handle);
    if (rc == PLUGINFS_OK) {
        ports->hold(ports->context, true);
    }
    ports->unlock(ports->context);
    if (rc == PLUGINFS_ERR_BUSY) {
        snprintf(reason, reason_size, "a plugin write is already open");
    } else if (rc != PLUGINFS_OK) {
        snprintf(reason, reason_size, "plugin storage would not take it (code %d)", (int) rc);
    }
    return rc == PLUGINFS_OK;
}

/* Ends the session: commits it when nothing failed, otherwise frees its reservation. */
static void close_session(install_job_t *job, bool commit)
{
    const plug_install_ports_t *ports = job->ports;
    ports->lock(ports->context);
    if (commit && pluginfs_write_end(ports->fs, &ports->fs->session) != PLUGINFS_OK) {
        fail(job, "plugin storage would not commit the file");
    } else if (!commit) {                                                     /* GUARD: cleanup on failure */
        pluginfs_write_abort(ports->fs, &ports->fs->session);
    }
    ports->hold(ports->context, false);
    ports->unlock(ports->context);
}

/* Refusals decided before any storage or network is touched; NULL when the request may run. */
static const char *refusal(const plug_install_ports_t *ports, const plug_install_request_t *request,
                           char *detail, size_t detail_size)
{
    if (!plug_install_id_ok(request->id)) {
        return "that is not a plugin id this board could hold";
    }
    if (request->local ? !plug_install_local_kind_ok(request->kind)
                       : !plug_install_kind_ok(request->kind, false)) {       /* GUARD: kind */
        return "that kind of app does not install from the store";
    }
    if ((!request->local && (request->url == NULL || request->url[0] == '\0')) || request->bytes == 0
        || (request->version != NULL && strlen(request->version) >= PLUGINFS_VERSION_LEN)) {
        return "the store's entry is incomplete";
    }
    if (!caps_announced(ports->announced, request->caps, detail, detail_size)) { /* GUARD: caps */
        return "this panel does not announce a capability the app needs";
    }
    if (ports->free_internal(ports->context) < PLUG_INSTALL_FLOOR_BYTES) {    /* GUARD: floor */
        return "too little internal memory is free to fetch it now";
    }
    return NULL;
}

bool plug_install_run(const plug_install_ports_t *ports, const plug_install_request_t *request,
                      char *reason, size_t reason_size)
{
    char detail[24] = "";
    const char *refused = refusal(ports, request, detail, sizeof detail);
    if (refused != NULL) {
        snprintf(reason, reason_size, "%s%s%s", refused, detail[0] ? ": " : "", detail);
        return false;
    }
    char filename[PLUGINFS_FILENAME_LEN];
    const char *extension = !strcmp(request->kind, "wasm") ? ".wasm" : ".json";     /* a module, or a document */
    int filename_length = snprintf(filename, sizeof filename, "%s%s", request->id, extension);
    if (filename_length >= (int) sizeof filename) {
        snprintf(reason, reason_size, "that id is too long for a file name");
        return false;
    }
    const char *version = request->version != NULL && request->version[0] != '\0' ? request->version : "1";
    if (!open_session(ports, request, filename, version, reason, reason_size)) {      /* GUARD: a refused begin fetches nothing */
        return false;
    }

    install_job_t job = { .ports = ports, .bytes = request->bytes };
    ports->fs->digest->init(job.digest_state);
    int fetched = ports->fetch(ports->context, request->url, take_piece, &job);
    if (fetched != 0) {
        fail(&job, "the fetch failed");
    }
    if (job.received != job.bytes) {                                          /* GUARD: body shorter than declared */
        fail(&job, "the file is shorter than the store declared");
    }
    uint8_t actual[PLUGINFS_SHA256_LEN];
    if (job.reason[0] == '\0') {
        ports->fs->digest->final(job.digest_state, actual);
        if (!request->local && memcmp(actual, request->sha256, sizeof actual) != 0) {   /* GUARD: sha256 */
            fail(&job, "the file does not match the store's sha256");
        }
    } else if (ports->fs->digest->abort != NULL) {
        ports->fs->digest->abort(job.digest_state);
    }
    close_session(&job, job.reason[0] == '\0');
    snprintf(reason, reason_size, "%s", job.reason);
    return job.reason[0] == '\0';
}

/* ---------------------------------------------------------------- the board */

#ifdef ESP_PLATFORM

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "ctrl_channel.h"       /* ctrl_caps(): what this panel announces */
#include "panel_ota_mqtt.h"     /* panel_ota_mqtt_hex32() */
#include "panel_plugfs.h"

static const char *TAG = "plugstore";

/* Defined by cap_https and cap_plugins when a set asked for them; weak for the reason panel_plug_req.c states. */
__attribute__((weak)) esp_err_t cap_https_get_stream(const char *url, plug_install_sink_t sink, void *sink_context);
__attribute__((weak)) void cap_plugins_provide_install(
    bool (*install)(const char *id, const char *kind, const char *url, uint32_t bytes, const char *sha256,
                    const char *version, const char *caps, char *why, size_t why_size),
    bool (*can_install)(const char *caps));
__attribute__((weak)) void cap_plugins_provide_local(
    bool (*put)(const char *id, const char *kind, uint32_t bytes, int (*pull)(void *, void *, size_t), void *context,
                char *why, size_t why_size),
    long (*read)(const char *id, void *out, size_t room));

/* The install in flight: the plugin worker writes it, the UI task reads it; `active` publishes `id` (release/acquire). */
static struct {
    char              id[PLUGINFS_PLUGIN_ID_LEN];
    volatile uint32_t written;
    uint32_t          total;
    bool              active;
} s_progress;

bool panel_plug_install_progress(char *id, size_t id_size, uint32_t *written, uint32_t *total)
{
    if (!__atomic_load_n(&s_progress.active, __ATOMIC_ACQUIRE)) {
        return false;
    }
    snprintf(id, id_size, "%s", s_progress.id);
    *written = s_progress.written;
    *total = s_progress.total;
    return true;
}

typedef struct {
    plug_install_sink_t sink;
    void               *context;
} counting_t;

static bool counting_sink(const void *data, size_t size, void *context)
{
    counting_t *counting = context;
    bool keep = counting->sink(data, size, counting->context);
    if (keep) {
        s_progress.written += (uint32_t) size;
    }
    return keep;
}

static void lock_storage(void *context) { (void) context; panel_plugfs_lock(); }
static void unlock_storage(void *context) { (void) context; panel_plugfs_unlock(); }
static void hold_storage(void *context, bool held) { (void) context; panel_plugfs_hold(held); }

static uint32_t free_internal(void *context)
{
    (void) context;
    return (uint32_t) heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
}

static void log_heap(const char *when)
{
    ESP_LOGW(TAG, "%s: heap_int %u heap_int_min %u", when,
             (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static int fetch_from_store(void *context, const char *url, plug_install_sink_t sink, void *sink_context)
{
    (void) context;
    log_heap("fetch start");
    counting_t counting = { .sink = sink, .context = sink_context };
    esp_err_t result = cap_https_get_stream(url, counting_sink, &counting);
    log_heap("fetch end");
    return result == ESP_OK ? 0 : (int) result;
}

static bool install(const char *id, const char *kind, const char *url, uint32_t bytes, const char *sha256,
                    const char *version, const char *caps, char *why, size_t why_size)
{
    plug_install_request_t request = { .id = id, .kind = kind, .url = url, .version = version, .caps = caps,
                                       .bytes = bytes };
    pluginfs_t *fs = panel_plugfs_fs();
    if (fs == NULL) {
        snprintf(why, why_size, "no persistent plugin storage on this target");
    } else if (cap_https_get_stream == NULL) {
        snprintf(why, why_size, "this image cannot fetch over HTTPS");
    } else if (sha256 == NULL || !panel_ota_mqtt_hex32(sha256, request.sha256)) {
        snprintf(why, why_size, "the store's sha256 is not 64 hex characters");
    } else {
        plug_install_ports_t ports = { .fs = fs, .announced = ctrl_caps(), .lock = lock_storage,
                                       .unlock = unlock_storage, .hold = hold_storage,
                                       .free_internal = free_internal, .fetch = fetch_from_store };
        snprintf(s_progress.id, sizeof s_progress.id, "%s", id);
        s_progress.total = bytes;
        s_progress.written = 0;
        __atomic_store_n(&s_progress.active, true, __ATOMIC_RELEASE);
        bool done = plug_install_run(&ports, &request, why, why_size);
        __atomic_store_n(&s_progress.active, false, __ATOMIC_RELEASE);
        ESP_LOGW(TAG, "install %s: %s", done ? "done" : "refused", done ? "" : why);
        return done;
    }
    return false;
}

/* A local upload's body, pulled in pieces into the installer's sink. @req PLG-186 */
typedef struct {
    int  (*pull)(void *context, void *out, size_t room);   /* bytes read, 0 at the end, below 0 failed */
    void *context;
} pulling_t;

static int fetch_pulled(void *context, const char *url, plug_install_sink_t sink, void *sink_context)
{
    (void) url;
    pulling_t *pulling = context;
    char piece[512];
    for (;;) {
        int got = pulling->pull(pulling->context, piece, sizeof piece);
        if (got <= 0) return got;
        if (!sink(piece, (size_t) got, sink_context)) return 0;   /* the sink said why */
    }
}

static bool put_local(const char *id, const char *kind, uint32_t bytes, int (*pull)(void *, void *, size_t),
                      void *context, char *why, size_t why_size)
{
    pulling_t pulling = { pull, context };
    plug_install_request_t request = { .id = id, .kind = kind, .bytes = bytes, .local = true };
    plug_install_ports_t ports = { .fs = panel_plugfs_fs(), .context = &pulling, .announced = ctrl_caps(),
                                   .lock = lock_storage, .unlock = unlock_storage, .hold = hold_storage,
                                   .free_internal = free_internal, .fetch = fetch_pulled };
    bool done = plug_install_run(&ports, &request, why, why_size);
    ESP_LOGW(TAG, "local %s %s: %s", id, done ? "stored" : "refused", done ? "" : why);
    return done;
}

/* `id`'s stored bytes into `out`; their length, or -1 when absent, busy or larger than `room`. */
static long read_local(const char *id, void *out, size_t room)
{
    panel_plugfs_entry_t entry;
    if (!panel_plugfs_find(id, &entry) || entry.length > room) return -1;
    panel_plugfs_lock();
    pluginfs_err_t result = pluginfs_read(panel_plugfs_fs(), id, out, (uint32_t) room);
    panel_plugfs_unlock();
    return result == PLUGINFS_OK ? (long) entry.length : -1;
}

/* Whether an app needing `caps` could install on this panel: the one allowed kind's capability and every name of `caps` announced. */
static bool can_install(const char *caps)
{
    char missing[24];
    return caps_announced(ctrl_caps(), PLUG_INSTALL_KIND_CAP, missing, sizeof missing)
        && caps_announced(ctrl_caps(), caps, missing, sizeof missing);
}

void panel_plug_install_start(void)
{
    panel_plugfs_mount();
    if (cap_plugins_provide_install != NULL && panel_plugfs_fs() != NULL) {
        cap_plugins_provide_install(install, can_install);
    }
    if (cap_plugins_provide_local != NULL && panel_plugfs_fs() != NULL) {
        cap_plugins_provide_local(put_local, read_local);
    }
}

#else   /* the host tier links main.c and has no storage to mount */

void panel_plug_install_start(void) {}
bool panel_plug_install_progress(char *id, size_t id_size, uint32_t *written, uint32_t *total)
{
    (void) id; (void) id_size; (void) written; (void) total;
    return false;
}

#endif
