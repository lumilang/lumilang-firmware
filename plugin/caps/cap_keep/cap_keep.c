/* @req PLG-25
 *
 *
 * `keep`, over NVS.
 *
 * This file is the only place in the plugin tree that includes nvs.h, and
 * that is the entire point of it. Everything a plugin persists arrives here,
 * gets a namespace it did not choose, gets counted against a quota, and gets
 * written; and a credential gets a marker that makes the ordinary read refuse
 * it.
 *
 * Layout in NVS
 * -------------
 * Namespace  `kp.<plugin>`, truncated to what NVS allows. The prefix is
 *            three characters this file adds and no caller can remove, which
 *            is what keeps `wifi` and `panelcfg` out of reach.
 * Key        the caller's key for an ordinary value; `!` followed by the
 *            caller's key for a secret. One byte, and it means the ordinary
 *            read can refuse a credential without a schema, a second
 *            namespace or a list of key names kept in sync by hand.
 */
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "cap_keep.h"
#include "cap_keep_app.h"

static const char *TAG = "cap_keep";

/* NVS allows fifteen characters and a terminator for both names. */
#define NS_MAX  16

/* ------------------------------------------------------------ names ----- */

/* `kp.` + the plugin's id, with anything that is not a plain identifier
 * character refused rather than mangled. A caller that passes something
 * strange gets an error, not a namespace nobody can predict. */
static bool ns_of(const char *plugin, char out[NS_MAX])
{
    if (!plugin || !*plugin) {
        return false;
    }
    for (const char *p = plugin; *p; p++) {
        bool ok = (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')
               || *p == '-' || *p == '_';
        if (!ok) {
            return false;
        }
    }
    /* Truncation is safe because test_boundaries.py refuses a set in which
     * two granted plugin ids share the first thirteen characters; without
     * that check two plugins could quietly land in one namespace. */
    snprintf(out, NS_MAX, "kp.%s", plugin);
    return true;
}

static bool key_ok(const char *key)
{
    return key && *key && strlen(key) <= CAP_KEEP_KEY_MAX && key[0] != '!';
}

/* The two names one caller key can have on the flash. */
static void plain(char out[NS_MAX], const char *key) { snprintf(out, NS_MAX, "%s", key); }
static void secret(char out[NS_MAX], const char *key) { snprintf(out, NS_MAX, "!%s", key); }

/* ------------------------------------------------------------ quota ----- */

/* What this plugin occupies: every key in its namespace, plus the length of
 * every value. Read off the flash rather than kept in a counter beside it,
 * because a counter and the thing it counts drift and the drift is only
 * discovered when a write is wrongly refused. A namespace holds a handful of
 * entries, so walking it costs nothing worth saving. */
static size_t used_in(const char *ns, const char *ignore_key)
{
    nvs_iterator_t it = NULL;
    size_t total = 0;

    esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_ANY, &it);
    while (err == ESP_OK && it) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (!ignore_key || strcmp(info.key, ignore_key) != 0) {
            total += strlen(info.key);
            nvs_handle_t h;
            if (nvs_open(ns, NVS_READONLY, &h) == ESP_OK) {
                size_t len = 0;
                if (nvs_get_str(h, info.key, NULL, &len) == ESP_OK) {
                    total += len;
                }
                nvs_close(h);
            }
        }
        err = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    return total;
}

size_t cap_keep_used(const char *plugin)
{
    char ns[NS_MAX];
    if (!ns_of(plugin, ns)) {
        return 0;
    }
    return used_in(ns, NULL);
}

/* ------------------------------------------------------------ reads ----- */

static esp_err_t read_one(const char *plugin, const char *key, char *out, size_t n,
                          bool want_secret)
{
    char ns[NS_MAX], mine[NS_MAX], other[NS_MAX];
    if (!ns_of(plugin, ns) || !key_ok(key) || !out || n == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (want_secret) {
        secret(mine, key);
        plain(other, key);
    } else {
        plain(mine, key);
        secret(other, key);
    }

    nvs_handle_t h;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;     /* nothing kept yet is not a failure */
    }

    size_t len = n;
    esp_err_t err = nvs_get_str(h, mine, out, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND && !want_secret) {
        /* The ordinary read finding a secret is the case this capability
         * exists to answer, and it answers it out loud rather than by
         * pretending the key is absent. A caller that gets NOT_FOUND may
         * reasonably write over it; one that gets NOT_ALLOWED may not. */
        size_t probe = 0;
        if (nvs_get_str(h, other, NULL, &probe) == ESP_OK) {
            nvs_close(h);
            return ESP_ERR_NOT_ALLOWED;
        }
    }
    nvs_close(h);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (err == ESP_ERR_NVS_INVALID_LENGTH) {
        return ESP_ERR_INVALID_SIZE;
    }
    return err;
}

esp_err_t cap_keep_get(const char *plugin, const char *key, char *out, size_t n)
{
    return read_one(plugin, key, out, n, false);
}

esp_err_t cap_keep_get_secret(const char *plugin, const char *key, char *out, size_t n)
{
    return read_one(plugin, key, out, n, true);
}

/* ----------------------------------------------------------- writes ----- */

static esp_err_t write_one(const char *plugin, const char *key, const char *value,
                           bool as_secret)
{
    char ns[NS_MAX], mine[NS_MAX], other[NS_MAX];
    if (!ns_of(plugin, ns) || !key_ok(key) || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t vlen = strlen(value);
    if (vlen > CAP_KEEP_VALUE_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (as_secret) {
        secret(mine, key);
        plain(other, key);
    } else {
        plain(mine, key);
        secret(other, key);
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s: NVS refused the namespace (%s); nothing will be kept",
                 plugin, esp_err_to_name(err));
        return err;
    }

    if (!as_secret) {
        /* Writing an ordinary value over a secret would make the credential
         * readable by the next cap_keep_get, which is the one thing the
         * marker is for. Erasing it deliberately is still allowed - that is
         * cap_keep_erase, and it says so at the call site. */
        size_t probe = 0;
        if (nvs_get_str(h, other, NULL, &probe) == ESP_OK) {
            nvs_close(h);
            return ESP_ERR_NOT_ALLOWED;
        }
    }

    /* The quota counts what this write will leave behind, not what is there
     * now: replacing a value with a shorter one must never be refused. */
    size_t after = used_in(ns, mine) + strlen(mine) + vlen + 1;
    if (after > CAP_KEEP_QUOTA) {
        nvs_close(h);
        ESP_LOGW(TAG, "%s: '%s' would take %u of %u bytes; refused",
                 plugin, key, (unsigned) after, (unsigned) CAP_KEEP_QUOTA);
        return ESP_ERR_NO_MEM;
    }

    err = nvs_set_str(h, mine, value);
    if (err == ESP_OK && as_secret) {
        /* Promoting a value to a secret leaves no readable copy behind. */
        nvs_erase_key(h, other);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t cap_keep_set(const char *plugin, const char *key, const char *value)
{
    return write_one(plugin, key, value, false);
}

esp_err_t cap_keep_set_secret(const char *plugin, const char *key, const char *value)
{
    return write_one(plugin, key, value, true);
}

esp_err_t cap_keep_erase(const char *plugin, const char *key)
{
    char ns[NS_MAX], a[NS_MAX], b[NS_MAX];
    if (!ns_of(plugin, ns) || !key_ok(key)) {
        return ESP_ERR_INVALID_ARG;
    }
    plain(a, key);
    secret(b, key);

    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) {
        return ESP_OK;              /* nothing kept: already gone */
    }
    nvs_erase_key(h, a);
    nvs_erase_key(h, b);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    return err;
}

#if PANEL_NETWORK_CONSENT || !defined(ESP_PLATFORM)   /* cap_python's: an image with the worker that stores. @req PLG-206 */
/* ------------------------------------------------------- a Python app's -- */

#define APP_LEAVES 64   /* entries of 32 bytes that stay for the panel's own settings */

static bool app_open(const char *app, const char *name, nvs_open_mode_t mode, nvs_handle_t *handle, esp_err_t *err)
{
    char ns[NS_MAX];
    size_t length = strlen(app), named = strlen(name);
    *err = ESP_ERR_INVALID_ARG;
    if (*app < 'a' || *app > 'z' || length >= NS_MAX || !named || named >= NS_MAX) return false;
    memcpy(ns, app, length + 1);
    ns[0] = (char) (*app - 'a' + '!');   /* `!` to `:`: see cap_keep_app.h */
    *err = nvs_open(ns, mode, handle);
    return *err == ESP_OK;
}

esp_err_t cap_keep_app_get(const char *app, const char *name, void *out, size_t *length)
{
    nvs_handle_t handle;
    esp_err_t err;
    if (!app_open(app, name, NVS_READONLY, &handle, &err)) return err == ESP_ERR_INVALID_ARG ? err : ESP_ERR_NOT_FOUND;
    err = nvs_get_blob(handle, name, out, length);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_INVALID_LENGTH || (err == ESP_OK && !out)) return ESP_ERR_INVALID_SIZE;
    return err == ESP_OK ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* Whether the bytes are there already. */
static bool app_holds(nvs_handle_t handle, const char *name, const void *data, size_t length)
{
    size_t kept = 0;
    if (nvs_get_blob(handle, name, NULL, &kept) != ESP_OK || kept != length) return false;
    void *old = malloc(length);
    bool same = old && nvs_get_blob(handle, name, old, &kept) == ESP_OK && !memcmp(old, data, length);
    free(old);
    return same;
}

/* What the app's other values take, their names included, and how many they are. */
static size_t app_used(nvs_handle_t handle, const char *name, size_t *others)
{
    size_t total = 0;
    *others = 0;
    nvs_iterator_t entry = NULL;
    for (esp_err_t err = nvs_entry_find_in_handle(handle, NVS_TYPE_BLOB, &entry); err == ESP_OK; err = nvs_entry_next(&entry)) {
        nvs_entry_info_t info;
        size_t length = 0;
        nvs_entry_info(entry, &info);
        if (strcmp(info.key, name) && nvs_get_blob(handle, info.key, NULL, &length) == ESP_OK) total += strlen(info.key) + length, ++*others;
    }
    nvs_release_iterator(entry);
    return total;
}

/* A value as the flash it takes. All apps together: 16,000 bytes at once, then 4 bytes a second; one that writes without a pause then
 * erases each page of the store 14 times a day, 19 years for the 100,000 times it is rated for. One app alone: half of both, so that it
 * leaves the other half to the rest. */
static bool app_may_write(const char *app, size_t length)
{
    enum { AT_ONCE = 16000, A_SECOND = 4, ENTRY = 32, APPS = 4 };
    static struct { char app[NS_MAX]; uint32_t paid_until; } s_shares[APPS];   /* seconds; the newest four that owe */
    static uint32_t s_paid_until;
    uint32_t now = (uint32_t) (esp_timer_get_time() / 1000000), cost = (uint32_t) (length + 3 * ENTRY) / A_SECOND;
    size_t at = 0, oldest = 0;
    while (at < APPS && strcmp(s_shares[at].app, app)) {
        if (s_shares[at].paid_until < s_shares[oldest].paid_until) oldest = at;
        at++;
    }
    uint32_t own = at < APPS ? s_shares[at].paid_until : 0;
    own = (own > now ? own : now) + 2 * cost;
    uint32_t all = (s_paid_until > now ? s_paid_until : now) + cost;
    if (own - now > AT_ONCE / A_SECOND || all - now > AT_ONCE / A_SECOND) return false;
    if (at == APPS) strcpy(s_shares[at = oldest].app, app);   /* app_open() knows it fits */
    s_shares[at].paid_until = own;
    s_paid_until = all;
    return true;
}

/* Whether a value of this length under this name keeps the app inside its bytes and its names. */
static bool app_fits(nvs_handle_t handle, const char *name, size_t length)
{
    size_t others = 0;
    return app_used(handle, name, &others) + strlen(name) + length <= CAP_KEEP_APP_QUOTA && others < CAP_KEEP_APP_NAMES;
}

static esp_err_t app_write(const char *app, nvs_handle_t handle, const char *name, const void *data, size_t length)
{
    nvs_stats_t stats;
    size_t kept = 0;
    if (!data && nvs_get_blob(handle, name, NULL, &kept) == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (data && app_holds(handle, name, data, length)) return ESP_OK;
    if (data && !app_fits(handle, name, length)) return ESP_ERR_INVALID_SIZE;
    if (data && (nvs_get_stats(NULL, &stats) != ESP_OK || stats.available_entries < APP_LEAVES + length / 32 + 3)) return ESP_ERR_NO_MEM;   /* the old value stays until the new one is whole */
    if (!app_may_write(app, data ? length : 0)) return ESP_ERR_NOT_FINISHED;
    esp_err_t err = data ? nvs_set_blob(handle, name, data, length) : nvs_erase_key(handle, name);
    if (err == ESP_ERR_NVS_NOT_ENOUGH_SPACE) return ESP_ERR_NO_MEM;
    return err == ESP_OK ? nvs_commit(handle) : err;
}

esp_err_t cap_keep_app_set(const char *app, const char *name, const void *data, size_t length)
{
    nvs_handle_t handle;
    esp_err_t err;
    if (!app_open(app, name, NVS_READWRITE, &handle, &err)) return err == ESP_ERR_NVS_NOT_ENOUGH_SPACE ? ESP_ERR_NO_MEM : err;
    err = app_write(app, handle, name, data, length);
    nvs_close(handle);
    return err;
}

esp_err_t cap_keep_app_forget(const char *app)
{
    nvs_handle_t handle;
    esp_err_t err;
    if (!app_open(app, "x", NVS_READWRITE, &handle, &err)) return err;
    err = nvs_erase_all(handle);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
#endif
