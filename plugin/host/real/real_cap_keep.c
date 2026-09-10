/* @req PLG-25
 * @req PLG-56
 *
 * The `keep` capability, off the ESP32: a real file under a sandboxed
 * directory, in place of NVS.
 *
 * plugin/host/fakes/fake_cap_keep.c is in-memory and starts empty on every
 * process, which is the right double for a plugin's own call sequence and
 * cannot answer the one thing `keep` exists for: a pairing token surviving
 * a reboot (this capability's own header - "the small things a plugin has
 * to remember" - says so in its first paragraph). This file is that answer
 * for the host tier, the way plugin/host/real/real_cap_tcp.c is for `tcp`.
 *
 * @mirrors plugin/caps/cap_keep/include/cap_keep.h
 *   cap_keep_get/set          an ordinary value, refused for an empty key,
 *                             one over CAP_KEEP_KEY_MAX, or one beginning
 *                             `!` (the marker a caller must not spell)
 *   cap_keep_get/set_secret   the same key space; an ordinary write over an
 *                             existing secret is refused, and the ordinary
 *                             read of one is too, not silently reinterpreted.
 *                             The reverse - a secret written over a plain
 *                             value - is a deliberate promotion, allowed,
 *                             and leaves no readable copy behind (write_one)
 *   cap_keep_erase            ESP_OK whether or not the key was there
 *   cap_keep_used             every key and value byte in this plugin's
 *                             namespace, walked off the filesystem rather
 *                             than kept in a counter - same reasoning as
 *                             the device file's used_in(): a counter and
 *                             the thing it counts drift
 *   CAP_KEEP_QUOTA            enforced identically, in bytes
 *
 * Layout on disk
 * ---------------
 * $CAP_KEEP_DIR/<plugin>/<key>        an ordinary value
 * $CAP_KEEP_DIR/<plugin>/!<key>       a secret - the same one-byte marker
 *                                     the device file's NVS key carries,
 *                                     because the marker is the mechanism,
 *                                     not an NVS detail
 *
 * `plugin` is already validated build-time on the device (CAP_KEEP_ID) and
 * is validated again here, at runtime, the same way the device file's
 * ns_of() does - lowercase, digits, `-`, `_` only - because a plugin id is
 * the one directory-name component this file did not choose.
 *
 * $CAP_KEEP_DIR is not invented here. Unset, this file makes one
 * mkdtemp(3) sandbox per process and never reuses it - the isolated-by-
 * default a test wants, printed once so a log says where. Set, it is used
 * as given and created if missing: the caller's job to point it at
 * wherever this platform's real per-app data directory is - on Android,
 * that plumbing does not exist yet (tracked separately; see the issue this
 * capability's survey filed for it).
 */
#include "cap_keep.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "esp_log.h"

static const char *TAG = "cap.keep.real";

#define PATH_MAX_LOCAL 512

static char s_base[PATH_MAX_LOCAL];
static bool s_have_base;

static bool ns_ok(const char *plugin)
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
    return true;
}

/* The device contract only refuses an empty key, one over CAP_KEEP_KEY_MAX,
 * or one starting with the secret marker - an NVS key is not a path and a
 * `/` or `..` in one is just an odd string. This file's keys ARE path
 * components, so it refuses more than the device does: anything but a plain
 * identifier character is ESP_ERR_INVALID_ARG here, the same code the
 * device already uses for a malformed key, not a new refusal a caller has
 * to learn about. No plugin in this tree passes cap_keep a key that is not
 * already alnum/-/_  (`grep cap_keep_.*_secret\|cap_keep_set\|cap_keep_get`
 * across plugin/plugins/), so this narrows nothing anyone depends on. */
static bool is_key_char(unsigned char c)
{
    return isalnum(c) || c == '-' || c == '_' || c == '.';
}

static bool key_ok(const char *key)
{
    if (!key || !*key || strlen(key) > CAP_KEEP_KEY_MAX || key[0] == '!') {
        return false;
    }
    for (const char *p = key; *p; p++) {
        if (!is_key_char((unsigned char) *p)) {
            return false;
        }
    }
    /* `.` is allowed above (a version-ish key like "fw.1.2" is plausible)
     * but never alone or doubled - the two spellings that reach a parent
     * directory. */
    return strcmp(key, ".") != 0 && strcmp(key, "..") != 0
        && strstr(key, "..") == NULL;
}

static const char *base_dir(void)
{
    if (s_have_base) {
        return s_base;
    }
    const char *env = getenv("CAP_KEEP_DIR");
    if (env && *env) {
        snprintf(s_base, sizeof(s_base), "%s", env);
        mkdir(s_base, 0700);
    } else {
        snprintf(s_base, sizeof(s_base), "/tmp/cap_keep-XXXXXX");
        if (!mkdtemp(s_base)) {
            /* No usable directory at all. Every call below fails closed
             * (ENOENT on open()), the same "nothing kept" answer a fresh
             * NVS partition gives - not a crash. */
            s_base[0] = '\0';
        } else {
            ESP_LOGI(TAG, "keep: no $CAP_KEEP_DIR, sandboxed at %s", s_base);
        }
    }
    s_have_base = true;
    return s_base;
}

static bool ns_path(const char *plugin, char out[PATH_MAX_LOCAL])
{
    if (!ns_ok(plugin) || !*base_dir()) {
        return false;
    }
    snprintf(out, PATH_MAX_LOCAL, "%s/%s", base_dir(), plugin);
    mkdir(out, 0700);
    return true;
}

static void key_path(const char *ns, const char *key, bool secret,
                     char out[PATH_MAX_LOCAL])
{
    snprintf(out, PATH_MAX_LOCAL, "%s/%s%s", ns, secret ? "!" : "", key);
}

/* Fills in `mine` (this call's own form of the key) and `other` (the
 * opposite one), and - for an ordinary get or set - refuses with
 * ESP_ERR_NOT_ALLOWED when `other` turns out to be a secret. read_one and
 * write_one both enforce this same rule, once each, on their own values;
 * this is the "does the opposite marker already exist" half they share. */
static esp_err_t other_marker_check(const char *ns, const char *key, bool secret,
                                    char mine[PATH_MAX_LOCAL],
                                    char other[PATH_MAX_LOCAL])
{
    key_path(ns, key, secret, mine);
    key_path(ns, key, !secret, other);
    if (!secret) {
        /* The ordinary call finding a secret is answered out loud, same as
         * the device file - a caller that gets NOT_FOUND may reasonably
         * write over it; one that gets NOT_ALLOWED may not. */
        struct stat st;
        if (stat(other, &st) == 0) {
            return ESP_ERR_NOT_ALLOWED;
        }
    }
    return ESP_OK;
}

/* Every regular file directly under `ns`, key bytes plus value bytes - mirrors
 * the device file's used_in() walking NVS the same way, byte for byte: the
 * device's NVS key already carries the `!` marker and its nvs_get_str() length
 * counts the string's terminator, so the on-disk name (marker included) and
 * st_size + 1 are what match it, not the stripped name and a bare st_size. */
static size_t used_in(const char *ns, const char *ignore_path)
{
    size_t total = 0;
    DIR *d = opendir(ns);
    if (!d) {
        return 0;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        char full[PATH_MAX_LOCAL];
        snprintf(full, sizeof(full), "%s/%s", ns, e->d_name);
        if (ignore_path && strcmp(full, ignore_path) == 0) {
            continue;
        }
        /* S_ISREG already excludes "." and ".." (both directories) - a
         * separate `d_name[0] == '.'` skip would also hide a key that
         * legitimately starts with `.`, undercounting it forever. */
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            total += strlen(e->d_name) + (size_t) st.st_size + 1;
        }
    }
    closedir(d);
    return total;
}

size_t cap_keep_used(const char *plugin)
{
    char ns[PATH_MAX_LOCAL];
    if (!ns_path(plugin, ns)) {
        return 0;
    }
    return used_in(ns, NULL);
}

static esp_err_t read_one(const char *plugin, const char *key, char *out,
                          size_t n, bool want_secret)
{
    char ns[PATH_MAX_LOCAL], mine[PATH_MAX_LOCAL], other[PATH_MAX_LOCAL];
    if (!ns_path(plugin, ns) || !key_ok(key) || !out || n == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t denied = other_marker_check(ns, key, want_secret, mine, other);
    if (denied != ESP_OK) {
        return denied;
    }

    /* The stored size decides overflow, not a short fread() plus feof():
     * fread() never touches the stream (and so never sets feof()) when a
     * value's length lands exactly on n-1, the ordinary case for a value at
     * or near a caller's buffer size - feof() only trips on a read that
     * actually runs past the end. */
    struct stat vst;
    if (stat(mine, &vst) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if ((size_t) vst.st_size >= n) {
        return ESP_ERR_INVALID_SIZE;
    }
    FILE *f = fopen(mine, "rb");
    if (!f) {
        return ESP_ERR_NOT_FOUND;
    }
    size_t r = fread(out, 1, (size_t) vst.st_size, f);
    fclose(f);
    out[r] = '\0';
    return ESP_OK;
}

esp_err_t cap_keep_get(const char *plugin, const char *key, char *out, size_t n)
{
    return read_one(plugin, key, out, n, false);
}

esp_err_t cap_keep_get_secret(const char *plugin, const char *key, char *out, size_t n)
{
    return read_one(plugin, key, out, n, true);
}

static esp_err_t write_one(const char *plugin, const char *key,
                           const char *value, bool as_secret)
{
    char ns[PATH_MAX_LOCAL], mine[PATH_MAX_LOCAL], other[PATH_MAX_LOCAL];
    if (!ns_path(plugin, ns) || !key_ok(key) || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t vlen = strlen(value);
    if (vlen > CAP_KEEP_VALUE_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t denied = other_marker_check(ns, key, as_secret, mine, other);
    if (denied != ESP_OK) {
        return denied;
    }

    /* strlen(key) + the marker byte a secret's entry name carries, + vlen + 1
     * for the terminator used_in() now counts on every stored value - the
     * same total the device tier's `strlen(mine) + vlen + 1` reaches with
     * its marker-inclusive `mine`. */
    size_t after = used_in(ns, mine) + strlen(key) + (as_secret ? 1 : 0)
                  + vlen + 1;
    if (after > CAP_KEEP_QUOTA) {
        ESP_LOGW(TAG, "%s: '%s' would take %u of %u bytes; refused",
                 plugin, key, (unsigned) after, (unsigned) CAP_KEEP_QUOTA);
        return ESP_ERR_NO_MEM;
    }

    FILE *f = fopen(mine, "wb");
    if (!f) {
        ESP_LOGW(TAG, "%s: could not open %s (%s); nothing will be kept",
                 plugin, mine, strerror(errno));
        return ESP_FAIL;
    }
    size_t w = fwrite(value, 1, vlen, f);
    fclose(f);
    if (w != vlen) {
        remove(mine);
        return ESP_FAIL;
    }
    if (as_secret) {
        /* Promoting to a secret leaves no readable copy behind. */
        remove(other);
    }
    return ESP_OK;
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
    char ns[PATH_MAX_LOCAL], a[PATH_MAX_LOCAL], b[PATH_MAX_LOCAL];
    if (!ns_path(plugin, ns) || !key_ok(key)) {
        return ESP_ERR_INVALID_ARG;
    }
    key_path(ns, key, false, a);
    key_path(ns, key, true, b);
    remove(a);
    remove(b);
    return ESP_OK;
}
