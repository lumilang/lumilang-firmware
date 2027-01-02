/* @req PLG-107 - see panel_plugfs.h. Moved out of panel_plug_mqtt.c, which compiles only with PANEL_MQTT_PLUG. */
#include "panel_plugfs.h"

/* ESP_PLATFORM: harness.py compiles every PANEL_SRCS file on the host, where there is no flash. */
#ifdef ESP_PLATFORM

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "plug.h"
#include "plug_bundle.h"
#include "pluginfs_esp.h"
#include "pluginfs_esp_digest.h"

static const char *TAG = "plugfs";

#if PANEL_NETWORK_CONSENT || !defined(ESP_PLATFORM)
/* cap_secret; weak so an image without it links. */
__attribute__((weak)) esp_err_t cap_secret_erase(const char *app, const char *name);
__attribute__((weak)) esp_err_t cap_keep_app_forget(const char *app);   /* cap_keep's, as above */
#endif

static struct {
    bool               mounted;
    bool               held;
    pluginfs_t         fs;
    pluginfs_backend_t dev;
    SemaphoreHandle_t  lock;

    /* The buffer behind each plugin's runtime override: reload() keeps the bytes, so only a later override or a removal may free them. @req PLG-50 */
    struct {
        char     id[PLUGINFS_PLUGIN_ID_LEN];
        uint8_t *bytes;
        uint32_t length;
    } loaded[PLUGINFS_MAX_ENTRIES];
    int loaded_count;

    /* The stored app on screen and the flash mapping it runs from; pinned while set. @req PLG-49 */
    char     open_id[PLUGINFS_PLUGIN_ID_LEN];
    uint32_t open_map;
#if PLUG_BUNDLE_OPENS
    char    *open_text;      /* a bundle's joined app, lent instead of the mapping (PLG-126) */
#endif
} pf;

const char *panel_plugfs_error_name(pluginfs_err_t code)
{
    switch (code) {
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

pluginfs_t *panel_plugfs_fs(void) { return pf.mounted ? &pf.fs : NULL; }

void panel_plugfs_lock(void)
{
    if (pf.lock) { xSemaphoreTake(pf.lock, portMAX_DELAY); }
}

void panel_plugfs_unlock(void)
{
    if (pf.lock) { xSemaphoreGive(pf.lock); }
}

void panel_plugfs_hold(bool held) { pf.held = held; }
bool panel_plugfs_held(void) { return pf.held; }

/* The lent id, and any set app with reload(): the host is chosen by plug.c
 * after take_stored() returns, so this file cannot name it without a race,
 * and replacing a host's bytes replaces the stored app it runs. */
static bool pinned(const char *id)
{
    if (pf.open_id[0] == '\0') {
        return false;
    }
    const plug_entry_t *p = plug_find(id);
    return !strncmp(pf.open_id, id, sizeof(pf.open_id))
        || (p != NULL && p->api != NULL && p->api->reload != NULL);
}

/* pluginfs_halt_entry_fn: called from inside a PluginFS call, so the lock is already held. */
static bool unpinned(void *context, const char *plugin_id)
{
    (void) context;
    return !pinned(plugin_id);
}

static int find_loaded(const char *id)
{
    for (int index = 0; index < pf.loaded_count; index++) {
        if (!strncmp(pf.loaded[index].id, id, PLUGINFS_PLUGIN_ID_LEN)) {
            return index;
        }
    }
    return -1;
}

/* Frees and forgets what `id`'s override last ran from; used when reload() refuses it and when the id is removed. @req PLG-50 */
static void drop_loaded(const char *id)
{
    int index = find_loaded(id);
    if (index >= 0) {
        free(pf.loaded[index].bytes);
        pf.loaded[index] = pf.loaded[pf.loaded_count - 1];
        pf.loaded_count--;
    }
}

void panel_plugfs_loaded_set(const char *id, uint8_t *bytes, uint32_t length)
{
    int index = find_loaded(id);
    if (index >= 0) {
        free(pf.loaded[index].bytes);
        pf.loaded[index].bytes = bytes;
        pf.loaded[index].length = length;
        return;
    }
    if (pf.loaded_count >= PLUGINFS_MAX_ENTRIES) {
        free(bytes);            /* PluginFS holds no more ids than this table has rows */
        return;
    }
    snprintf(pf.loaded[pf.loaded_count].id, sizeof(pf.loaded[0].id), "%s", id);
    pf.loaded[pf.loaded_count].bytes = bytes;
    pf.loaded[pf.loaded_count].length = length;
    pf.loaded_count++;
}

#if PLUG_BUNDLE_OPENS
/* PSRAM where the board has it, else the internal heap. */
static void *allocate_unpacked(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
}

/* A mapped bundle joined into the app it packs, the mapping dropped; NULL with the reason. @req PLG-126 */
static const uint8_t *unpack(const uint8_t *mapped, uint32_t stored, size_t *length, char *why, size_t why_size)
{
    size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), external = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    bool watched = heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
    int64_t start = esp_timer_get_time();
    pf.open_text = plug_bundle_join(mapped, stored, lumibundle_port_ops(), allocate_unpacked, length, why, why_size);
    int64_t took = esp_timer_get_time() - start;
    size_t internal_low = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    size_t external_low = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    if (watched) heap_caps_monitor_local_minimum_free_size_stop();
    pluginfs_esp_unmap(pf.open_map);
    printf("@@UNPACK {\"stored\":%u,\"joined\":%u,\"us\":%lld,\"internal_peak\":%d,\"external_peak\":%d}\n",
           (unsigned) stored, pf.open_text ? (unsigned) *length : 0u, (long long) took,
           watched ? (int) (internal - internal_low) : -1, watched ? (int) (external - external_low) : -1);
    return (const uint8_t *) pf.open_text;
}
#endif

static const uint8_t *take_stored(const char *id, size_t *length, char *why, size_t why_size)
{
    panel_plugfs_lock();
    const uint8_t *bytes = NULL;
    int cost = 0;
    const struct plugstore_entry *entry = pluginfs_find(&pf.fs, id);
    if (entry == NULL) {
        snprintf(why, why_size, "not on this board's storage");
    } else if (pf.fs.busy) {
        snprintf(why, why_size, "a push is in progress");
    } else {
        size_t before = esp_get_free_heap_size();
        bytes = pluginfs_esp_map(&pf.dev, entry->start_block, entry->length, &pf.open_map);
        cost = (int) before - (int) esp_get_free_heap_size();
        *length = entry->length;
        if (bytes == NULL) {
            snprintf(why, why_size, "its blocks could not be mapped");
        }
#if PLUG_BUNDLE_OPENS   /* off, the installer refused every bundle, and a pushed one is refused by every host */
        else if (plug_bundle_is(bytes, entry->length)) {
            bytes = unpack(bytes, entry->length, length, why, why_size);
        }
#endif
        if (bytes != NULL) {
            snprintf(pf.open_id, sizeof(pf.open_id), "%s", id);
        }
    }
    panel_plugfs_unlock();
    if (bytes != NULL) {
        printf("@@STORED {\"id\":\"%s\",\"len\":%u,\"map_heap\":%d}\n", id, (unsigned) *length, cost);
    }
    return bytes;
}

/* The host gets back what it ran before the loan - a live override for its own id, else its linked bytes - and only then is the mapping dropped, since reload() waits out any call still reading it. */
static void give_stored(const plug_entry_t *host)
{
    panel_plugfs_lock();
    if (host != NULL && host->api->reload != NULL) {
        int index = find_loaded(host->id);
        host->api->reload(index < 0 ? NULL : pf.loaded[index].bytes, index < 0 ? 0 : pf.loaded[index].length);
    }
#if PLUG_BUNDLE_OPENS
    if (pf.open_text != NULL) {
        free(pf.open_text);
        pf.open_text = NULL;
    } else
#endif
    if (pf.open_id[0] != '\0') {
        pluginfs_esp_unmap(pf.open_map);
    }
    pf.open_id[0] = '\0';
    panel_plugfs_unlock();
}

#if PANEL_NETWORK_CONSENT
/* The yes is the entry's trusted bit, which a new copy lacks; the open entry is pinned, so it names what was asked about. @req PLG-150 */
static bool open_allowed(void)
{
    panel_plugfs_lock();
    bool allowed = pluginfs_is_trusted(&pf.fs, pf.open_id);
    panel_plugfs_unlock();
    return allowed;
}

static bool allow_open(void)
{
    panel_plugfs_lock();
    pluginfs_err_t result = pluginfs_set_trusted(&pf.fs, pf.open_id, true);
    panel_plugfs_unlock();
    return result == PLUGINFS_OK;
}
#endif

static const plug_store_t STORE = {
    .take = take_stored, .give = give_stored,
#if PANEL_NETWORK_CONSENT
    .allowed = open_allowed, .allow = allow_open,
#endif
};

void panel_plugfs_mount(void)
{
    if (pf.mounted) {
        return;
    }
    uint32_t total_blocks = 0;
    if (!pluginfs_esp_backend(&pf.dev, &total_blocks)) {
        ESP_LOGW(TAG, "no `storage` partition on this target: every plugin write is refused");
        return;
    }
    pluginfs_err_t rc = pluginfs_mount(&pf.fs, &pf.dev, total_blocks, PLUGINFS_RESERVE_PCT_DEFAULT,
                                       pluginfs_esp_psa_digest_ops());
    if (rc == PLUGINFS_ERR_TABLE_CORRUPT) {
        /* A blank partition: pluginfs_mount() will not format on its own, so this is the one place that does, once. */
        rc = pluginfs_format(&pf.dev, total_blocks);
        if (rc == PLUGINFS_OK) {
            rc = pluginfs_mount(&pf.fs, &pf.dev, total_blocks, PLUGINFS_RESERVE_PCT_DEFAULT,
                                pluginfs_esp_psa_digest_ops());
        }
    }
    if (rc != PLUGINFS_OK) {
        ESP_LOGW(TAG, "pluginfs mount failed (%s): every plugin write is refused", panel_plugfs_error_name(rc));
        return;
    }
    pluginfs_set_halt_entry_hook(&pf.fs, unpinned, NULL);
    pf.lock = xSemaphoreCreateMutex();
    pf.mounted = true;
    plug_set_store(&STORE);
    ESP_LOGW(TAG, "plugin storage mounted: %u blocks (%u free)", (unsigned) total_blocks,
             (unsigned) pluginfs_free_blocks(&pf.fs));
}

size_t panel_plugfs_list(panel_plugfs_entry_t *out, size_t max)
{
    if (!pf.mounted) {
        return 0;
    }
    panel_plugfs_lock();
    size_t count = 0;
    for (uint32_t index = 0; index < pf.fs.entry_count; index++) {
        const struct plugstore_entry *entry = &pf.fs.entries[index];
        if (pluginfs_find(&pf.fs, entry->plugin_id) != entry) {   /* reserved, or still being moved */
            continue;
        }
        if (count < max) {
            snprintf(out[count].id, sizeof(out[count].id), "%s", entry->plugin_id);
            snprintf(out[count].version, sizeof(out[count].version), "%s", entry->version);
            out[count].length = entry->length;
        }
        count++;
    }
    panel_plugfs_unlock();
    return count;
}

bool panel_plugfs_find(const char *id, panel_plugfs_entry_t *out)
{
    if (!pf.mounted || id == NULL) {
        return false;
    }
    panel_plugfs_lock();
    const struct plugstore_entry *entry = pluginfs_find(&pf.fs, id);
    if (entry != NULL && out != NULL) {
        snprintf(out->id, sizeof(out->id), "%s", entry->plugin_id);
        snprintf(out->version, sizeof(out->version), "%s", entry->version);
        out->length = entry->length;
    }
    panel_plugfs_unlock();
    return entry != NULL;
}

bool panel_plugfs_remove_locked(const char *id, char *why, size_t why_size)
{
    if (!pf.mounted) {
        snprintf(why, why_size, "no persistent plugin storage on this target");
        return false;
    }
    if (pf.fs.busy) {
        snprintf(why, why_size, "a push is in progress - finish it or abort it first");
        return false;
    }
    pluginfs_err_t rc = pluginfs_remove(&pf.fs, id);
    if (rc != PLUGINFS_OK) {
        snprintf(why, why_size, "pluginfs would not remove '%s' (%s)", id, panel_plugfs_error_name(rc));
        return false;
    }
#if PANEL_NETWORK_CONSENT || !defined(ESP_PLATFORM)
    if (cap_secret_erase) {
        cap_secret_erase(id, NULL);   /* a removed app's secrets go with it @req SEC-67 */
    }
    if (cap_keep_app_forget) {
        cap_keep_app_forget(id);   /* and what it stored @req PLG-206 */
    }
#endif
    /* A plugin running this id as its override goes back to its linked bytes (reload(NULL, 0)); best effort, a refusal keeps the old bytes until its next stop(). @req PLG-50 */
    const plug_entry_t *plugin = plug_find(id);
    if (plugin != NULL && plugin->api != NULL && plugin->api->reload != NULL
        && plugin->api->reload(NULL, 0) == ESP_OK) {
        drop_loaded(id);
    }
    return true;
}

bool panel_plugfs_remove(const char *id, char *why, size_t why_size)
{
    if (id == NULL || id[0] == '\0' || strlen(id) >= PLUGINFS_PLUGIN_ID_LEN) {
        snprintf(why, why_size, "that is not a plugin id this board could hold");
        return false;
    }
    panel_plugfs_lock();
    bool gone = panel_plugfs_remove_locked(id, why, why_size);
    panel_plugfs_unlock();
    return gone;
}

#else  /* host: nothing is mounted */

#include <stdio.h>

void panel_plugfs_mount(void) {}
pluginfs_t *panel_plugfs_fs(void) { return NULL; }
void panel_plugfs_lock(void) {}
void panel_plugfs_unlock(void) {}
void panel_plugfs_hold(bool held) { (void) held; }
bool panel_plugfs_held(void) { return false; }
const char *panel_plugfs_error_name(pluginfs_err_t code) { (void) code; return "unknown pluginfs error"; }
size_t panel_plugfs_list(panel_plugfs_entry_t *out, size_t max) { (void) out; (void) max; return 0; }
bool panel_plugfs_find(const char *id, panel_plugfs_entry_t *out) { (void) id; (void) out; return false; }
void panel_plugfs_loaded_set(const char *id, uint8_t *bytes, uint32_t length) { (void) id; (void) bytes; (void) length; }

bool panel_plugfs_remove_locked(const char *id, char *why, size_t why_size)
{
    (void) id;
    snprintf(why, why_size, "this image carries no plugin storage");
    return false;
}

bool panel_plugfs_remove(const char *id, char *why, size_t why_size)
{
    return panel_plugfs_remove_locked(id, why, why_size);
}

#endif
