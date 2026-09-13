#pragma once
/*
 * `keep`, as a WASM-hosted plugin can reach it.
 *
 * cap_time_wasm.h is the shape this follows, and PLG-62 carries the general
 * argument: the translation from a capability's C functions to the five
 * shapes cap_wasm.h's import table can carry lives beside the capability's
 * own header, so a shim spends one line on it. What is local to this file:
 *
 *   - cap_keep_get and cap_keep_get_secret each take a key in and hand a
 *     value out in one call - a shape none of cap_wasm.h's five carry, the
 *     same gap requirements/PLG-62.md's own note names. cap_ws_wasm.h already
 *     resolves an equivalent problem for `websocket`'s open, which also has
 *     to report something it did not take as an argument: split the one verb
 *     into a CAP_WASM_HOST_SI that does the work and answers with a length
 *     or a negative code, and a CAP_WASM_HOST_BUF that hands back the bytes
 *     of whatever the SI half just produced. Six entries rather than four,
 *     for the ordinary and secret read alike.
 *
 *   - One static value, not two. `select` and `select_secret` both write into
 *     the same buffer, because at most one read is ever in flight from a
 *     single call site the way cap_ws_wasm_s_msg holds one message - a module
 *     that wants both a key's value and its secret sibling calls select,
 *     read, select_secret, read, in that order, the same way a module reads
 *     any other host-published buffer before making the next call that could
 *     overwrite it.
 *
 *   - Negative codes are esp_err_t, negated, the same way cap_ws_wasm_open
 *     negates cap_ws_err_t. NVS is fast and every verb here answers at once,
 *     so nothing here is CAP_WASM_BLOCKS and there is no waiting half to
 *     write.
 *
 *   - `set` and `set_secret` take "key|value" in one string, split on the
 *     first '|' the way cap_ws_wasm_open's fields are - value is everything
 *     after it verbatim, not re-split, because a pairing token or a name is
 *     free to hold '|' itself and only the key is not.
 *
 *   - Header-only and `static inline`, so cap_keep gains no dependency on
 *     cap_wasm and an image composed without `wasm` is unchanged.
 *
 * `CAP_KEEP_ID` is not defined here. Every call into cap_keep.h takes it, and
 * it arrives the way it does for a linked plugin: whichever native shim
 * includes this header defines it in its own CMakeLists.txt, and
 * plugin/test/test_boundaries.py's check_keep_grants checks it against that
 * plugin's own id. A WASM module reaches no such macro - it only ever spells
 * a key, never a plugin id - which is exactly what keeps one module from
 * reading another plugin's drawer: the identity is decided on the host side
 * of the import table, not carried across it.
 */
/* @req PLG-62 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cap_keep.h"
#include "cap_wasm.h"

/* What the last select (ordinary or secret) produced. One buffer: see the
 * header comment for why a module never needs two live at once. */
static char    cap_keep_wasm_s_val[CAP_KEEP_VALUE_MAX + 1];
static int32_t cap_keep_wasm_s_len;

/* ------------------------------------------------------------- selecting */

static inline int32_t cap_keep_wasm_select_one(const char *key, bool secret)
{
    cap_keep_wasm_s_val[0] = 0;
    cap_keep_wasm_s_len = 0;
    esp_err_t err = secret
        ? cap_keep_get_secret(CAP_KEEP_ID, key, cap_keep_wasm_s_val,
                              sizeof cap_keep_wasm_s_val)
        : cap_keep_get(CAP_KEEP_ID, key, cap_keep_wasm_s_val,
                      sizeof cap_keep_wasm_s_val);
    if (err != ESP_OK) {
        return -(int32_t) err;
    }
    cap_keep_wasm_s_len = (int32_t) strlen(cap_keep_wasm_s_val);
    return cap_keep_wasm_s_len;
}

/* The length of `key`'s ordinary value, or a negated esp_err_t - NOT_FOUND,
 * NOT_ALLOWED (this key is a secret), INVALID_SIZE (CAP_KEEP_VALUE_MAX was
 * not enough, which cannot happen through this buffer but is answered
 * honestly rather than assumed away) among them. cap_keep_wasm_read() hands
 * back the bytes. */
static inline int32_t cap_keep_wasm_select(const char *key)
{
    return cap_keep_wasm_select_one(key, false);
}

/* Same, through cap_keep_get_secret. */
static inline int32_t cap_keep_wasm_select_secret(const char *key)
{
    return cap_keep_wasm_select_one(key, true);
}

/* The bytes of whichever select ran last, truncated to `cap` the way
 * cap_ws_wasm_msg truncates a message - half a token is not a shorter token,
 * but a module that asked for less room than the select reported gets what
 * fits rather than nothing. */
static inline int32_t cap_keep_wasm_read(char *buf, uint32_t cap)
{
    uint32_t n = cap_keep_wasm_s_len > 0 ? (uint32_t) cap_keep_wasm_s_len : 0;
    if (n + 1 > cap) {
        n = cap ? cap - 1 : 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        buf[i] = cap_keep_wasm_s_val[i];
    }
    if (cap) {
        buf[n] = 0;
    }
    return (int32_t) n;
}

/* ----------------------------------------------------------- writing --- */

/* "key|value", split on the first '|' - the same shape cap_ws_wasm_field()
 * already is, kept local rather than shared across the two headers: a
 * capability's own wasm bridge depending on a different capability's would
 * be a new coupling neither needs, for a handful of lines. The caller here
 * takes only one split (key, then the rest verbatim as value - a value is
 * free to hold '|' itself, only the key is not), where cap_ws_wasm_open
 * calls its copy several times over one string; that difference in how
 * many fields a caller peels off is the only reason the two exist twice. */
static inline const char *cap_keep_wasm_key_of(const char *s, char *out, size_t n)
{
    size_t w = 0;
    while (*s && *s != '|') {
        if (w + 1 < n) {
            out[w++] = *s;
        }
        s++;
    }
    out[w] = 0;
    return *s ? s + 1 : s;
}

static inline int32_t cap_keep_wasm_write_one(const char *args, bool secret)
{
    char key[CAP_KEEP_KEY_MAX + 1];
    const char *value = cap_keep_wasm_key_of(args, key, sizeof key);
    esp_err_t err = secret ? cap_keep_set_secret(CAP_KEEP_ID, key, value)
                          : cap_keep_set(CAP_KEEP_ID, key, value);
    return err == ESP_OK ? 0 : -(int32_t) err;
}

/* "key|value". 0 written, or a negated esp_err_t - INVALID_ARG (a bad key),
 * INVALID_SIZE (value over CAP_KEEP_VALUE_MAX), NOT_ALLOWED (this key already
 * holds a secret), NO_MEM (the plugin's quota). */
static inline int32_t cap_keep_wasm_set(const char *args)
{
    return cap_keep_wasm_write_one(args, false);
}

/* Same, through cap_keep_set_secret - the one call that turns a key into
 * something cap_keep_wasm_select (not _secret) will refuse to hand back. */
static inline int32_t cap_keep_wasm_set_secret(const char *args)
{
    return cap_keep_wasm_write_one(args, true);
}

/* Always 0: cap_keep_erase() cannot fail, the same reason cap_ws_wasm_close()
 * is always 0 - a module erasing a key it never wrote is not an error, it is
 * the key already being gone. */
static inline int32_t cap_keep_wasm_erase(const char *key)
{
    cap_keep_erase(CAP_KEEP_ID, key);
    return 0;
}

/* The six entries a host adds to its table to grant a module `keep`. */
#define CAP_KEEP_WASM_HOSTS                                                          \
    { "cap_keep_select",        CAP_WASM_HOST_SI,  (void *) cap_keep_wasm_select },        \
    { "cap_keep_select_secret", CAP_WASM_HOST_SI,  (void *) cap_keep_wasm_select_secret }, \
    { "cap_keep_read",          CAP_WASM_HOST_BUF, (void *) cap_keep_wasm_read },          \
    { "cap_keep_set",           CAP_WASM_HOST_SI,  (void *) cap_keep_wasm_set },           \
    { "cap_keep_set_secret",    CAP_WASM_HOST_SI,  (void *) cap_keep_wasm_set_secret },    \
    { "cap_keep_erase",         CAP_WASM_HOST_SI,  (void *) cap_keep_wasm_erase }
