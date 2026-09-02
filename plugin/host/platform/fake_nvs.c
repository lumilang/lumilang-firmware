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
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "platform.h"

#define MAX_ENTRIES 96
#define NS_MAX      16
#define KEY_MAX     16
#define VAL_MAX     320
#define MAX_HANDLES 8

typedef enum { T_NONE = 0, T_STR, T_I32, T_U8 } type_t;

typedef struct {
    char    ns[NS_MAX];
    char    key[KEY_MAX];
    type_t  type;
    char    str[VAL_MAX];
    int32_t i32;
    uint8_t u8;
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
static int       s_commits;
static int       s_erases;
static int       s_refuse_writes;

/* ------------------------------------------------------------- the store */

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
        esp_err_t err = s_init_err;
        /* The two errors main.c recovers from are recovered from by erasing,
         * and an erase clears the fault - otherwise the recovery loop in
         * app_main() would never terminate, which is not what the device
         * does. */
        return err;
    }
    s_inited = true;
    return ESP_OK;
}

esp_err_t nvs_flash_erase(void)
{
    s_n = 0;
    s_init_err = ESP_OK;
    s_erases++;
    return ESP_OK;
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
        if (strcmp(s_ent[i].ns, h->ns) != 0) {
            s_ent[w++] = s_ent[i];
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
    *out = h;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    handle_t *h;
    esp_err_t err = writable(handle, &h);
    if (err != ESP_OK) {
        return err;
    }
    if (!key || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(value) >= VAL_MAX) {
        return ESP_ERR_NVS_VALUE_TOO_LONG;
    }
    entry_t *e = make(h->ns, key);
    if (!e) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    e->type = T_STR;
    snprintf(e->str, sizeof(e->str), "%s", value);
    return ESP_OK;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value,
                      size_t *length)
{
    handle_t *h = held(handle);
    if (!h) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    if (!key || !length) {
        return ESP_ERR_INVALID_ARG;
    }
    entry_t *e = find(h->ns, key);
    if (!e) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (e->type != T_STR) {
        return ESP_ERR_NVS_TYPE_MISMATCH;
    }
    size_t need = strlen(e->str) + 1;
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
    memcpy(out_value, e->str, need);
    *length = need;
    return ESP_OK;
}

esp_err_t nvs_set_i32(nvs_handle_t handle, const char *key, int32_t value)
{
    handle_t *h;
    esp_err_t err = writable(handle, &h);
    if (err != ESP_OK) {
        return err;
    }
    entry_t *e = make(h->ns, key);
    if (!e) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    e->type = T_I32;
    e->i32 = value;
    return ESP_OK;
}

esp_err_t nvs_get_i32(nvs_handle_t handle, const char *key, int32_t *out_value)
{
    handle_t *h = held(handle);
    if (!h) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    entry_t *e = find(h->ns, key);
    if (!e) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (e->type != T_I32) {
        return ESP_ERR_NVS_TYPE_MISMATCH;
    }
    *out_value = e->i32;
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    handle_t *h;
    esp_err_t err = writable(handle, &h);
    if (err != ESP_OK) {
        return err;
    }
    entry_t *e = make(h->ns, key);
    if (!e) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    e->type = T_U8;
    e->u8 = value;
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *out_value)
{
    handle_t *h = held(handle);
    if (!h) {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    entry_t *e = find(h->ns, key);
    if (!e) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (e->type != T_U8) {
        return ESP_ERR_NVS_TYPE_MISMATCH;
    }
    *out_value = e->u8;
    return ESP_OK;
}

/* --------------------------------------------------- what a scenario drives */

void fake_nvs_reset(void)
{
    s_n = 0;
    s_commits = 0;
    s_erases = 0;
    s_refuse_writes = 0;
    s_init_err = ESP_OK;
    s_inited = false;
    memset(s_handle, 0, sizeof(s_handle));
}

void fake_nvs_restart(void)
{
    /* The store survives; the handles and the "have I been initialised"
     * flag do not. That difference is the whole of what NVS is for. */
    s_inited = false;
    memset(s_handle, 0, sizeof(s_handle));
}

void fake_nvs_flash_fail(esp_err_t err) { s_init_err = err; }

void fake_nvs_put_str(const char *ns, const char *key, const char *value)
{
    entry_t *e = make(ns, key);
    if (e) {
        e->type = T_STR;
        snprintf(e->str, sizeof(e->str), "%s", value ? value : "");
    }
}

void fake_nvs_put_i32(const char *ns, const char *key, int32_t value)
{
    entry_t *e = make(ns, key);
    if (e) {
        e->type = T_I32;
        e->i32 = value;
    }
}

void fake_nvs_put_u8(const char *ns, const char *key, uint8_t value)
{
    entry_t *e = make(ns, key);
    if (e) {
        e->type = T_U8;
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
