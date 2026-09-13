#pragma once
/*
 * `wol`, as a WASM-hosted plugin can reach it.
 *
 * cap_time_wasm.h is the shape this follows and PLG-62 carries the argument
 * for it: the translation from a capability's C functions to the five shapes
 * cap_wasm.h's import table can carry lives beside the capability's own
 * header, so a shim spends one line on it. What is local to this file:
 *
 *   - One entry, because cap_wol.h is one function. It is CAP_WASM_HOST_SI
 *     the way cap_tcp_probe() and cap_time's own verbs are: a one-shot call
 *     that reports success or a reason it did not, with more than one
 *     argument riding in as one '|'-separated string - cap_ws_wasm.h's own
 *     idiom for the same problem.
 *
 *   - Not CAP_WASM_BLOCKS. A magic packet is one UDP send with nothing to
 *     wait for (cap_wol.h's own header: "fire-and-forget by nature"), so
 *     there is no verb here for a module to suspend on.
 *
 *   - The sign convention departs from cap_ws_wasm_open's on purpose. That
 *     one negates cap_ws_err_t, whose values are a small positive enum a
 *     caller acts on (CLOSED vs UNAUTHORIZED vs TIMEOUT drive three
 *     different pairing outcomes). cap_wol_wake() returns esp_err_t, and
 *     ESP_FAIL is -1 - negating it would collide with this file's own
 *     success value of 1. cap_wol_wake() has one caller-visible distinction
 *     anyway (a copy left, or none did; see cap_wol.h), so this collapses
 *     every non-OK result to CAP_WOL_WASM_FAIL rather than carry a
 *     mis-signed esp_err_t across the boundary.
 *
 *   - Header-only and `static inline`, so cap_wol gains no dependency on
 *     cap_wasm and an image composed without `wasm` is unchanged.
 */
/* @req PLG-62 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cap_wasm.h"
#include "cap_wol.h"

/* Bad args: `args` was not "12 hex characters|ip-or-empty". Distinct from
 * CAP_WOL_WASM_FAIL so a module built against this header can tell a
 * malformed call from a packet that genuinely did not go - not that either
 * one is anything but "nothing was sent" to a module, which cap_wol.h's own
 * fire-and-forget contract already says a caller may not read as "the TV is
 * on" either way. */
#define CAP_WOL_WASM_BAD_ARGS (-1)
#define CAP_WOL_WASM_FAIL     (-2)

static inline int cap_wol_wasm_nib(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 12 hex characters to 6 bytes - cap_ws_wasm_unhex's own idiom, sized for a
 * MAC rather than a certificate pin. */
static inline bool cap_wol_wasm_unhex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int hi = cap_wol_wasm_nib(s[i * 2]), lo = cap_wol_wasm_nib(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t) ((hi << 4) | lo);
    }
    return s[n * 2] == 0;
}

/* '|' is the separator, the same field() every multi-argument verb in this
 * tree uses (cap_ws_wasm_field's own idiom): `ip` is last, so an empty ip
 * field is unambiguous rather than a MAC that happened to run long.
 *
 * Zero-fills the rest of `out` rather than writing only the terminator at
 * `out[w]`: cap_wol_wasm_unhex() below reads a fixed 12-character window
 * of `mac_hex` regardless of where this terminator landed, so an `args`
 * shorter than 12 hex characters used to leave the tail of `mac_hex`
 * uninitialised stack memory for that read - real, found by clang-tidy's
 * clang-analyzer-core.CallAndMessage under PLG-90 - rather than the
 * intended "reads a `\0`, nib() refuses it" bound. */
static inline const char *cap_wol_wasm_field(const char *s, char *out, size_t n)
{
    size_t w = 0;
    while (*s && *s != '|') {
        if (w + 1 < n) {
            out[w++] = *s;
        }
        s++;
    }
    memset(out + w, 0, n - w);
    return *s ? s + 1 : s;
}

/* "mac_hex|ip_or_empty". 1 if a copy left, CAP_WOL_WASM_BAD_ARGS for a
 * malformed call, CAP_WOL_WASM_FAIL if cap_wol_wake() sent nothing. */
static inline int32_t cap_wol_wasm_wake(const char *args)
{
    char mac_hex[16];
    char ip[48];
    args = cap_wol_wasm_field(args, mac_hex, sizeof mac_hex);
    cap_wol_wasm_field(args, ip, sizeof ip);

    uint8_t mac[6];
    if (!cap_wol_wasm_unhex(mac_hex, mac, sizeof mac)) {
        return CAP_WOL_WASM_BAD_ARGS;
    }
    esp_err_t err = cap_wol_wake(mac, ip[0] ? ip : NULL);
    return err == ESP_OK ? 1 : CAP_WOL_WASM_FAIL;
}

/* The one entry a host adds to its table to grant a module `wol`. */
#define CAP_WOL_WASM_HOSTS                                              \
    { "cap_wol_wake", CAP_WASM_HOST_SI, (void *) cap_wol_wasm_wake }
