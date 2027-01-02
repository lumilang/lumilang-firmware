/* @req PLG-30
 * @req PLAB-16
 *
 * The `nvs_flash` binding's double.
 *
 * @mirrors components/nvs_flash/include/nvs.h
 * @mirrors components/nvs_flash/include/nvs_flash.h
 *   refuse  nvs_open(NVS_READONLY) on a namespace   -> ESP_ERR_NVS_NOT_FOUND
 *           that has never been written
 *   accept  nvs_open(NVS_READWRITE) on the same     -> ESP_OK, and the
 *                                                      namespace now exists
 *   refuse  a key that is absent                    -> ESP_ERR_NVS_NOT_FOUND,
 *                                                      out_value untouched
 *   refuse  a value that does not fit the caller's  -> ESP_ERR_NVS_INVALID_LENGTH,
 *           buffer                                     out_value untouched,
 *                                                      *length set to what it
 *                                                      would need
 *   refuse  a set through a read-only handle        -> ESP_ERR_NVS_READ_ONLY
 *   refuse  nvs_erase_key of a key that is not      -> ESP_ERR_NVS_NOT_FOUND
 *           there
 *   accept  nvs_get_str(NULL, &len)                 -> ESP_OK, *length set to
 *                                                      the size required
 *
 * Four of those are branches panel/main takes on purpose. panel_config.c
 * treats a namespace with no `id` in it as not a configuration, on the
 * argument that half a pin map is worse than none; panel_wifi.c decides which
 * screen the board boots on from whether nvs_get_str finds two keys;
 * panel_store.c relies on erase_key answering NOT_FOUND for a panel that was
 * never pointed at a channel; and main.c recovers from NO_FREE_PAGES by
 * erasing. A double that answered ESP_OK where the real one refuses would
 * make every one of those branches unreachable on this tier.
 *
 * The value that does not fit is the one worth stating twice. The real API
 * leaves out_value untouched and reports the length required, so a caller
 * that ignores the error reads its own uninitialised buffer - which is what
 * makes ignoring it a bug rather than a truncation. A double that truncated
 * instead would make that bug pass here.
 *
 * @double-uses-real panel/main/panel_config.c
 *
 * panel_config.c is pure logic with this binding at the leaf: 350 lines of
 * key names, defaults and validation over nvs_get_*. So the harness compiles
 * that file unchanged and supplies only what it delegates to, and its
 * behaviour under test is not a model of the configuration reader, it *is*
 * the configuration reader. Same for panel/main/store_url.c, which has no
 * platform under it at all and is simply compiled.
 *
 * What is not here: there is no flash. No wear, no page compaction, no
 * encryption, no partition table, and no way for a write to be lost between
 * commit and the next boot. See plugin/host/README.md.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "esp_partition.h"   // @mirrors components/esp_partition/include/esp_partition.h
#include "platform.h"

#define MAX_ENTRIES 96
#define NS_MAX      16
#define KEY_MAX     16
#define VAL_MAX     320
#define MAX_HANDLES 8

typedef enum { T_NONE = 0, T_STR, T_I32, T_U8, T_BLOB } type_t;

typedef struct {
    char    ns[NS_MAX];
    char    key[KEY_MAX];
    type_t  type;
    char    str[VAL_MAX];
    int32_t i32;
    uint8_t u8;
    uint8_t *blob;
    size_t  blob_size;
} entry_t;

typedef struct {
    bool            open;
    char            ns[NS_MAX];
    nvs_open_mode_t mode;
} handle_t;

static entry_t   s_ent[MAX_ENTRIES];
static int       s_n;
static handle_t  s_handle[MAX_HANDLES];
static bool      s_inited;
static esp_err_t s_init_err;
static bool      s_init_stuck;   /* an erase does not clear s_init_err */
static bool      s_read_only;    /* mounted by nvs_flash_init_partition_ptr() from a read-only partition */
static int       s_commits;
static int       s_erases;
static int       s_refuse_writes;
static int       s_writes_before_cut = -1;   /* -1: the power stays on */
static bool      s_cut;
static bool      s_corrupt_next_blob;
static size_t    s_available = 500;   /* nvs_get_stats()'s, whatever is stored */

struct nvs_opaque_iterator_t {   // namecheck: ok ESP-IDF's opaque iterator type
    char       ns[NS_MAX];
    nvs_type_t type;
    int        at;
};

/* ------------------------------------------------------------- the store */

/* False once the power is cut: the write, and every one after it, never lands. */
static bool power_holds(void)
{
    if (s_writes_before_cut == 0) {
        s_cut = true;
    }
    if (s_cut) {
        return false;
    }
    if (s_writes_before_cut > 0) {
        s_writes_before_cut--;
    }
    return true;
}

static void retype(entry_t *entry, type_t type)
{
    free(entry->blob);
    entry->blob = NULL;
    entry->blob_size = 0;
    entry->type = type;
}

static void drop_all(void)
{
    for (int entry_index = 0; entry_index < s_n; entry_index++) {
        retype(&s_ent[entry_index], T_NONE);
    }
    s_n = 0;
}

static entry_t *find(const char *ns, const char *key)
{
    for (int i = 0; i < s_n; i++) {
        if (!strcmp(s_ent[i].ns, ns) && !strcmp(s_ent[i].key, key)) {
            return &s_ent[i];
        }
    }
    return NULL;
}

static entry_t *make(const char *ns, const char *key)
{
    entry_t *e = find(ns, key);
    if (e) {
        return e;
    }
    if (s_n >= MAX_ENTRIES) {
        return NULL;
    }
    e = &s_ent[s_n++];
    memset(e, 0, sizeof(*e));
    snprintf(e->ns, sizeof(e->ns), "%s", ns);
    snprintf(e->key, sizeof(e->key), "%s", key);
    return e;
}

static bool ns_exists(const char *ns)
{
    for (int i = 0; i < s_n; i++) {
        if (!strcmp(s_ent[i].ns, ns)) {
            return true;
        }
    }
    return false;
}

static handle_t *held(nvs_handle_t h)
{
    if (h == 0 || h > MAX_HANDLES) {
        return NULL;
    }
    handle_t *r = &s_handle[h - 1];
    return r->open ? r : NULL;
}

/* ---------------------------------------------------------- the bindings */

esp_err_t nvs_flash_init(void)
{
    if (s_init_err != ESP_OK) {
        return s_init_err;
    }
    s_inited = true;
    s_read_only = false;
    return ESP_OK;
}

esp_err_t nvs_flash_erase(void)
{
    drop_all();
    s_init_err = s_init_stuck ? s_init_err : ESP_OK;
    s_erases++;
    return ESP_OK;
}

static const esp_partition_t s_partition = {
    .type = ESP_PARTITION_TYPE_DATA, .subtype = ESP_PARTITION_SUBTYPE_DATA_NVS, .size = 0x6000, .label = "nvs"};

const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label)
{
    (void) type, (void) subtype, (void) label;
    return &s_partition;
}

esp_err_t nvs_flash_init_partition_ptr(const esp_partition_t *partition)   // namecheck: ok ESP-IDF's signature
{
    bool read_only_mounts = partition && partition->readonly && s_init_err == ESP_ERR_NVS_NO_FREE_PAGES;
    if (!partition || (s_init_err != ESP_OK && !read_only_mounts)) {
        return partition ? s_init_err : ESP_ERR_INVALID_ARG;
    }
    s_inited = true;
    s_read_only = partition->readonly;
    return ESP_OK;
}

esp_err_t nvs_flash_deinit_partition(const char *partition_label)   // namecheck: ok ESP-IDF's signature
{
    (void) partition_label;
    s_inited = s_read_only = false;
    memset(s_handle, 0, sizeof(s_handle));
    return ESP_OK;
}

esp_err_t nvs_open_from_partition(const char *part_name, const char *namespace_name, nvs_open_mode_t open_mode, nvs_handle_t *out_handle)
{
    (void) part_name;
    return nvs_open(namespace_name, open_mode, out_handle);
}

esp_err_t nvs_open(const char *namespace_name, nvs_open_mode_t open_mode,
                   nvs_handle_t *out_handle)
{
    if (!namespace_name || !out_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_inited) {
        return ESP_ERR_NVS_NOT_INITIALIZED;
    }
    if (s_read_only && open_mode != NVS_READONLY) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (strlen(namespace_name) >= NS_MAX) {
        return ESP_ERR_NVS_INVALID_NAME;
    }
    if (open_mode == NVS_READONLY && !ns_exists(namespace_name)) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (!s_handle[i].open) {
            s_handle[i].open = true;
            s_handle[i].mode = open_mode;
            snprintf(s_handle[i].ns, sizeof(s_handle[i].ns), "%s",
                     namespace_name);
            *out_handle = (nvs_handle_t) (i + 1);
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

void nvs_close(nvs_handle_t handle)
{
    handle_t *h = held(handle);
    if (h) {
        h->open = false;
    }
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    if (!held(handle)) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    s_commits++;
    return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t handle)
{
    handle_t *h = held(handle);
    if (!h) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    if (h->mode == NVS_READONLY) {
        return ESP_ERR_NVS_READ_ONLY;
    }
    int w = 0;
    for (int i = 0; i < s_n; i++) {
        if (strcmp(s_ent[i].ns, h->ns) != 0 || !power_holds()) {
            s_ent[w++] = s_ent[i];
        } else {
            retype(&s_ent[i], T_NONE);
        }
    }
    s_n = w;
    s_erases++;
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    handle_t *h = held(handle);
    if (!h) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    if (h->mode == NVS_READONLY) {
        return ESP_ERR_NVS_READ_ONLY;
    }
    entry_t *e = find(h->ns, key);
    if (!e) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (!power_holds()) {
        return ESP_FAIL;
    }
    retype(e, T_NONE);
    *e = s_ent[--s_n];
    return ESP_OK;
}

/* A write, with the two refusals every set shares. */
static esp_err_t writable(nvs_handle_t handle, handle_t **out)
{
    handle_t *h = held(handle);
    if (!h) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    if (h->mode == NVS_READONLY) {
        return ESP_ERR_NVS_READ_ONLY;
    }
    if (s_refuse_writes > 0) {
        s_refuse_writes--;
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    if (!power_holds()) {
        return ESP_FAIL;
    }
    *out = h;
    return ESP_OK;
}

/* The entry `key` of a handle's namespace, made if new, as `type`: what every set does once writable() let it. */
static esp_err_t slot(const handle_t *opened, const char *key, type_t type, entry_t **out)
{
    entry_t *entry = key ? make(opened->ns, key) : NULL;
    if (!entry) {
        return key ? ESP_ERR_NVS_NOT_ENOUGH_SPACE : ESP_ERR_INVALID_ARG;
    }
    retype(entry, type);
    *out = entry;
    return ESP_OK;
}

/* The entry `key` of a handle's namespace when it is a `type`: what every get refuses first. */
static esp_err_t readable(nvs_handle_t handle, const char *key, type_t type, entry_t **out)
{
    handle_t *opened = held(handle);
    if (!opened) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    entry_t *entry = key ? find(opened->ns, key) : NULL;
    if (!entry) {
        return key ? ESP_ERR_NVS_NOT_FOUND : ESP_ERR_INVALID_ARG;
    }
    if (entry->type != type) {
        return ESP_ERR_NVS_TYPE_MISMATCH;
    }
    *out = entry;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    handle_t *opened;
    entry_t *entry;
    esp_err_t result = writable(handle, &opened);
    if (result != ESP_OK) {
        return result;
    }
    if (!key || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(value) >= VAL_MAX) {
        return ESP_ERR_NVS_VALUE_TOO_LONG;
    }
    result = slot(opened, key, T_STR, &entry);
    if (result == ESP_OK) {
        snprintf(entry->str, sizeof(entry->str), "%s", value);
    }
    return result;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value,
                      size_t *length)
{
    entry_t *entry;
    esp_err_t result = length ? readable(handle, key, T_STR, &entry) : ESP_ERR_INVALID_ARG;
    if (result != ESP_OK) {
        return result;
    }
    size_t need = strlen(entry->str) + 1;
    if (!out_value) {
        *length = need;                 /* the WinAPI-style length query */
        return ESP_OK;
    }
    if (*length < need) {
        /* Nothing written. A caller that ignores this reads its own
         * uninitialised buffer, on the panel and here alike - which is what
         * makes ignoring it a bug and not a truncation. */
        *length = need;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(out_value, entry->str, need);
    *length = need;
    return ESP_OK;
}

esp_err_t nvs_set_i32(nvs_handle_t handle, const char *key, int32_t value)
{
    handle_t *opened;
    entry_t *entry;
    esp_err_t result = writable(handle, &opened);
    if (result == ESP_OK) {
        result = slot(opened, key, T_I32, &entry);
    }
    if (result == ESP_OK) {
        entry->i32 = value;
    }
    return result;
}

esp_err_t nvs_get_i32(nvs_handle_t handle, const char *key, int32_t *out_value)
{
    entry_t *entry;
    esp_err_t result = readable(handle, key, T_I32, &entry);
    if (result == ESP_OK) {
        *out_value = entry->i32;
    }
    return result;
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    handle_t *opened;
    entry_t *entry;
    esp_err_t result = writable(handle, &opened);
    if (result == ESP_OK) {
        result = slot(opened, key, T_U8, &entry);
    }
    if (result == ESP_OK) {
        entry->u8 = value;
    }
    return result;
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *out_value)
{
    entry_t *entry;
    esp_err_t result = readable(handle, key, T_U8, &entry);
    if (result == ESP_OK) {
        *out_value = entry->u8;
    }
    return result;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length)
{
    handle_t *opened;
    entry_t *entry;
    esp_err_t result = writable(handle, &opened);
    if (result != ESP_OK) {
        return result;
    }
    uint8_t *copy = value || !length ? malloc(length ? length : 1) : NULL;
    if (!copy) {
        return value || !length ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_ARG;
    }
    memcpy(copy, value, length);
    if (s_corrupt_next_blob && length) {
        s_corrupt_next_blob = false;
        copy[length / 2] ^= 0x10;   /* lands, says ESP_OK, and is not what was written */
    }
    result = slot(opened, key, T_BLOB, &entry);
    if (result != ESP_OK) {
        free(copy);
        return result;
    }
    entry->blob = copy;
    entry->blob_size = length;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out_value, size_t *length)
{
    entry_t *entry;
    esp_err_t result = length ? readable(handle, key, T_BLOB, &entry) : ESP_ERR_INVALID_ARG;
    if (result != ESP_OK) {
        return result;
    }
    if (out_value && *length < entry->blob_size) {
        *length = entry->blob_size;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    if (out_value) {
        memcpy(out_value, entry->blob, entry->blob_size);
    }
    *length = entry->blob_size;
    return ESP_OK;
}

esp_err_t nvs_get_stats(const char *part_name, nvs_stats_t *nvs_stats)   // namecheck: ok ESP-IDF's signature
{
    (void) part_name;
    memset(nvs_stats, 0, sizeof(*nvs_stats));
    nvs_stats->available_entries = s_available;
    return ESP_OK;
}

static nvs_type_t type_of(const entry_t *entry)
{
    return entry->type == T_STR ? NVS_TYPE_STR : entry->type == T_I32 ? NVS_TYPE_I32 : entry->type == T_U8 ? NVS_TYPE_U8 : NVS_TYPE_BLOB;
}

/* The next entry of the iterator's namespace and type at or after `from`, or -1. */
static int next_match(const struct nvs_opaque_iterator_t *cursor, int from)
{
    for (int entry_index = from; entry_index < s_n; entry_index++) {
        const entry_t *entry = &s_ent[entry_index];
        if (!strcmp(entry->ns, cursor->ns) && (cursor->type == NVS_TYPE_ANY || cursor->type == type_of(entry))) {
            return entry_index;
        }
    }
    return -1;
}

static esp_err_t find_in(const char *namespace_name, nvs_type_t type, nvs_iterator_t *output_iterator)
{
    struct nvs_opaque_iterator_t probe = {.type = type};
    snprintf(probe.ns, sizeof(probe.ns), "%s", namespace_name);
    probe.at = next_match(&probe, 0);
    if (probe.at < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *output_iterator = malloc(sizeof(probe));
    if (!*output_iterator) {
        return ESP_ERR_NO_MEM;
    }
    **output_iterator = probe;
    return ESP_OK;
}

esp_err_t nvs_entry_find_in_handle(nvs_handle_t handle, nvs_type_t type, nvs_iterator_t *output_iterator)   // namecheck: ok ESP-IDF's signature
{
    if (!output_iterator) {
        return ESP_ERR_INVALID_ARG;
    }
    *output_iterator = NULL;
    handle_t *opened = held(handle);
    return opened ? find_in(opened->ns, type, output_iterator) : ESP_ERR_NVS_INVALID_HANDLE;
}

esp_err_t nvs_entry_find(const char *part_name, const char *namespace_name, nvs_type_t type, nvs_iterator_t *output_iterator)   // namecheck: ok ESP-IDF's signature
{
    if (!part_name || !output_iterator) {
        return ESP_ERR_INVALID_ARG;
    }
    *output_iterator = NULL;
    return s_inited && namespace_name ? find_in(namespace_name, type, output_iterator) : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_entry_next(nvs_iterator_t *iterator)   // namecheck: ok ESP-IDF's signature
{
    if (!iterator || !*iterator) {
        return ESP_ERR_INVALID_ARG;
    }
    (*iterator)->at = next_match(*iterator, (*iterator)->at + 1);
    if ((*iterator)->at < 0) {
        free(*iterator);
        *iterator = NULL;
        return ESP_ERR_NVS_NOT_FOUND;
    }
    return ESP_OK;
}

esp_err_t nvs_entry_info(const nvs_iterator_t iterator, nvs_entry_info_t *out_info)   // namecheck: ok ESP-IDF's signature
{
    if (!iterator || !out_info || iterator->at < 0 || iterator->at >= s_n) {
        return ESP_ERR_INVALID_ARG;
    }
    const entry_t *entry = &s_ent[iterator->at];
    snprintf(out_info->namespace_name, sizeof(out_info->namespace_name), "%s", entry->ns);
    snprintf(out_info->key, sizeof(out_info->key), "%s", entry->key);
    out_info->type = type_of(entry);
    return ESP_OK;
}

void nvs_release_iterator(nvs_iterator_t iterator)   // namecheck: ok ESP-IDF's signature
{
    free(iterator);
}

/* --------------------------------------------------- what a scenario drives */

void fake_nvs_reset(void)
{
    drop_all();
    s_writes_before_cut = -1;
    s_cut = false;
    s_corrupt_next_blob = false;
    s_available = 500;
    s_commits = 0;
    s_erases = 0;
    s_refuse_writes = 0;
    s_init_err = ESP_OK;
    s_init_stuck = false;
    s_inited = s_read_only = false;
    memset(s_handle, 0, sizeof(s_handle));
}

void fake_nvs_restart(void)
{
    /* The store survives; the handles and the "have I been initialised"
     * flag do not. That difference is the whole of what NVS is for. */
    s_inited = false;
    memset(s_handle, 0, sizeof(s_handle));
    s_writes_before_cut = -1;   /* and the power is back */
    s_cut = false;
}

void fake_nvs_flash_fail(esp_err_t answer, bool erase_clears)
{
    s_init_err = answer;
    s_init_stuck = !erase_clears;
}

void fake_nvs_put_str(const char *ns, const char *key, const char *value)
{
    entry_t *e = make(ns, key);
    if (e) {
        retype(e, T_STR);
        snprintf(e->str, sizeof(e->str), "%s", value ? value : "");
    }
}

void fake_nvs_put_i32(const char *ns, const char *key, int32_t value)
{
    entry_t *e = make(ns, key);
    if (e) {
        retype(e, T_I32);
        e->i32 = value;
    }
}

void fake_nvs_put_u8(const char *ns, const char *key, uint8_t value)
{
    entry_t *e = make(ns, key);
    if (e) {
        retype(e, T_U8);
        e->u8 = value;
    }
}

const char *fake_nvs_get_str(const char *ns, const char *key)
{
    entry_t *e = find(ns, key);
    return (e && e->type == T_STR) ? e->str : NULL;
}

bool fake_nvs_has(const char *ns, const char *key)
{
    return find(ns, key) != NULL;
}

int fake_nvs_entry_count(void)  { return s_n; }
int fake_nvs_commit_count(void) { return s_commits; }
int fake_nvs_erased(void)       { return s_erases; }

void fake_nvs_refuse_writes(int n) { s_refuse_writes = n; }

void fake_nvs_cut_after(int writes)
{
    s_writes_before_cut = writes;
    s_cut = false;
}

bool fake_nvs_was_cut(void) { return s_cut; }

void fake_nvs_available(size_t entries) { s_available = entries; }

void fake_nvs_corrupt_next_blob(void) { s_corrupt_next_blob = true; }

uint8_t *fake_nvs_blob(const char *ns, const char *key, size_t *size)
{
    entry_t *entry = find(ns, key);
    if (!entry || entry->type != T_BLOB) {
        return NULL;
    }
    *size = entry->blob_size;
    return entry->blob;
}

int fake_nvs_count(const char *ns)
{
    int count = 0;
    for (int entry_index = 0; entry_index < s_n; entry_index++) {
        count += !strcmp(s_ent[entry_index].ns, ns);
    }
    return count;
}
