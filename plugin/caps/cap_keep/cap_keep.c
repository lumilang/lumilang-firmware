/* @req PLG-25
 * @req BIZ-4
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
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "cap_keep.h"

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
