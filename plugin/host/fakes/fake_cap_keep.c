/* @req PLG-21
 * @req PLG-25
 *
 * A fake of the `keep` capability: the plugin's own key/value memory, in
 * memory, starting empty.
 *
 * This replaces plugin/host/shim/nvs.h, which existed only because the
 * first plugin that paired reached around the capabilities and called ESP-IDF's NVS
 * directly - the harness had to stand in for a boundary that was not there.
 * Now there is one, so the stand-in belongs here with the other fakes, where
 * test_boundaries.py checks it is exactly the capability's width.
 *
 * Refusing by default, like every other fake: a run starts from a panel that
 * has never seen this plugin, so every get misses and a plugin that only
 * works because a previous case left something behind cannot hide. A test
 * that wants a panel which is already paired says so with fake_keep_seed().
 *
 * The quota is enforced here too, at the same number. A refusal a plugin
 * will meet on the device and never on the host is a refusal nobody writes
 * the handling for.
 *
 * @mirrors plugin/caps/cap_keep/cap_keep.c
 *   refuse  an empty key, one over CAP_KEEP_KEY_MAX, or one beginning `!`
 *                                     -> ESP_ERR_INVALID_ARG. The `!` is the
 *                                        marker the capability puts in front
 *                                        of a secret, so a caller must not be
 *                                        able to write one itself
 *   refuse  a NULL out, or n == 0     -> ESP_ERR_INVALID_ARG
 *   refuse  a value over CAP_KEEP_VALUE_MAX
 *                                     -> ESP_ERR_INVALID_SIZE
 *   refuse  a buffer the value does not fit in, terminator included
 *                                     -> ESP_ERR_INVALID_SIZE
 *   answer  nothing kept under that key
 *                                     -> ESP_ERR_NOT_FOUND, which a caller
 *                                        may write over
 *   refuse  an ordinary get of a secret
 *                                     -> ESP_ERR_NOT_ALLOWED, out loud rather
 *                                        than as an absence, because a caller
 *                                        that gets NOT_FOUND may overwrite the
 *                                        credential and one that gets
 *                                        NOT_ALLOWED may not
 *   answer  a secret get of an ordinary value
 *                                     -> ESP_ERR_NOT_FOUND
 *   refuse  set over an existing secret
 *                                     -> ESP_ERR_NOT_ALLOWED; erasing it
 *                                        deliberately is still cap_keep_erase
 *   accept  set_secret over an ordinary value
 *                                     -> promotes it, leaving no readable
 *                                        copy behind
 *   refuse  a write that would leave the plugin over CAP_KEEP_QUOTA
 *                                     -> ESP_ERR_NO_MEM, counted the same way:
 *                                        what the write leaves behind rather
 *                                        than what is there now, so replacing
 *                                        a value with a shorter one is never
 *                                        refused, and a secret's key costs the
 *                                        extra byte its `!` takes on the flash
 *   accept  erase of a key that is not there
 *                                     -> ESP_OK; already gone is not a failure
 *
 * The one refusal not reproduced: the real ns_of() rejects a plugin id
 * holding anything but [a-z0-9_-] with ESP_ERR_INVALID_ARG, because that id
 * becomes an NVS namespace. Here the id is a lookup key with no such
 * alphabet, so a strange one is accepted. No plugin can reach that branch -
 * the id is its manifest's, which test_boundaries.py already constrains - so
 * it is a gap in the double rather than a hole in the boundary, and it is
 * written down here rather than left to be discovered.
 */
#include "cap_keep.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define MAX_ENT 32

static struct {
    bool used;
    bool secret;
    char plugin[32];
    char key[CAP_KEEP_KEY_MAX + 1];
    char val[CAP_KEEP_VALUE_MAX + 1];
} s_ent[MAX_ENT];

void fake_keep_reset(void)
{
    memset(s_ent, 0, sizeof(s_ent));
}

static int find(const char *plugin, const char *key)
{
    for (int i = 0; i < MAX_ENT; i++) {
        if (s_ent[i].used && !strcmp(s_ent[i].plugin, plugin)
            && !strcmp(s_ent[i].key, key)) {
            return i;
        }
    }
    return -1;
}

static bool args_ok(const char *plugin, const char *key)
{
    return plugin && *plugin && key && *key
        && strlen(key) <= CAP_KEEP_KEY_MAX && key[0] != '!';
}

/* The device counts key bytes and value bytes off the flash; so does this,
 * at the same number, so a plugin meets the same refusal in both places. */
static size_t used(const char *plugin, const char *ignore_key)
{
    size_t total = 0;
    for (int i = 0; i < MAX_ENT; i++) {
        if (!s_ent[i].used || strcmp(s_ent[i].plugin, plugin)) {
            continue;
        }
        if (ignore_key && !strcmp(s_ent[i].key, ignore_key)) {
            continue;
        }
        total += strlen(s_ent[i].key) + s_ent[i].secret;
        total += strlen(s_ent[i].val) + 1;
    }
    return total;
}

/* --- the capability's own surface ------------------------------------- */

size_t cap_keep_used(const char *plugin)
{
    return plugin ? used(plugin, NULL) : 0;
}

static esp_err_t read_one(const char *plugin, const char *key, char *out, size_t n,
                          bool want_secret)
{
    if (!args_ok(plugin, key) || !out || n == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    int i = find(plugin, key);
    if (i < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (s_ent[i].secret != want_secret) {
        /* An ordinary read of a credential is refused out loud, and a secret
         * read of an ordinary value is not a thing the caller meant. */
        return s_ent[i].secret ? ESP_ERR_NOT_ALLOWED : ESP_ERR_NOT_FOUND;
    }
    if (strlen(s_ent[i].val) + 1 > n) {
        return ESP_ERR_INVALID_SIZE;
    }
    snprintf(out, n, "%s", s_ent[i].val);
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

static esp_err_t write_one(const char *plugin, const char *key, const char *value,
                           bool as_secret)
{
    if (!args_ok(plugin, key) || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(value) > CAP_KEEP_VALUE_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    int i = find(plugin, key);
    if (i >= 0 && s_ent[i].secret && !as_secret) {
        return ESP_ERR_NOT_ALLOWED;
    }
    size_t after = used(plugin, key) + strlen(key) + as_secret + strlen(value) + 1;
    if (after > CAP_KEEP_QUOTA) {
        return ESP_ERR_NO_MEM;
    }
    if (i < 0) {
        for (i = 0; i < MAX_ENT && s_ent[i].used; i++) { }
        if (i == MAX_ENT) {
            return ESP_ERR_NO_MEM;
        }
        s_ent[i].used = true;
        snprintf(s_ent[i].plugin, sizeof(s_ent[i].plugin), "%s", plugin);
        snprintf(s_ent[i].key, sizeof(s_ent[i].key), "%s", key);
    }
    s_ent[i].secret = as_secret;
    snprintf(s_ent[i].val, sizeof(s_ent[i].val), "%s", value);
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
    if (!args_ok(plugin, key)) {
        return ESP_ERR_INVALID_ARG;
    }
    int i = find(plugin, key);
    if (i >= 0) {
        memset(&s_ent[i], 0, sizeof(s_ent[i]));
    }
    return ESP_OK;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_keep_seed(const char *plugin, const char *key, const char *value)
{
    write_one(plugin, key, value, false);
}

void fake_keep_seed_secret(const char *plugin, const char *key, const char *value)
{
    write_one(plugin, key, value, true);
}

/* A test's window onto what the plugin kept, secrets included. That is the
 * one place a credential is legitimately readable without going through
 * cap_keep_get_secret, and it is legitimate because this file is never in a
 * firmware image: it exists so a test can assert that a token was stored, and
 * stored as a secret, which is the property worth asserting. */
const char *fake_keep_peek(const char *plugin, const char *key, bool *is_secret)
{
    if (!plugin || !key) {
        return NULL;
    }
    int i = find(plugin, key);
    if (i < 0) {
        return NULL;
    }
    if (is_secret) {
        *is_secret = s_ent[i].secret;
    }
    return s_ent[i].val;
}

/* Fill a plugin's allowance to within `spare` bytes, so a test can watch it
 * meet the refusal rather than reason about when it would. */
void fake_keep_fill(const char *plugin, size_t spare)
{
    fake_keep_reset();
    size_t room = CAP_KEEP_QUOTA > spare ? CAP_KEEP_QUOTA - spare : 0;
    char val[CAP_KEEP_VALUE_MAX + 1];
    for (int n = 0; room > 8 && n < MAX_ENT; n++) {
        char key[CAP_KEEP_KEY_MAX + 2];   /* the longest "fill%d", so gcc sees it fit */
        snprintf(key, sizeof(key), "fill%d", n);
        size_t want = room - strlen(key) - 1;
        if (want > CAP_KEEP_VALUE_MAX) {
            want = CAP_KEEP_VALUE_MAX;
        }
        memset(val, 'x', want);
        val[want] = '\0';
        if (write_one(plugin, key, val, false) != ESP_OK) {
            break;
        }
        room -= strlen(key) + want + 1;
    }
}
