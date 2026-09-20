#pragma once
/*
 * `https.json`, as a WASM-hosted plugin can reach it - and the first
 * module-facing bridge published by a plugin rather than by a capability
 * under plugin/caps/.
 *
 * cap_https_wasm.h is the shape this follows almost line for line: the same
 * suspend protocol (cap_wasm_async_start(), cap_wasm_suspend(), a generation
 * counter), the same "one request in flight, which is what cap_wasm's single
 * worker already allows", the same `static` state in a header because that
 * state is per-image exactly as the published import table is. PLG-62 carries
 * the general argument for putting the translation beside the header it
 * translates. What is local to this file:
 *
 *   - WHY THIS EXISTS AT ALL, since `https` already has a bridge. cap_https
 *     refuses a response that does not fit the caller's buffer rather than
 *     truncating it (cap_https.h: ESP_ERR_INVALID_SIZE), and a real Samsung
 *     set's `GET /api/v2/` answers 1276 bytes - measured, PLG-19 and #459,
 *     after a 1024-byte buffer refused one whole and the panel said "no TVs
 *     found". Native samsung-tv stopped carrying a buffer for it and moved to
 *     https_json_get(), whose held state is bounded by the number of paths
 *     asked for and not by the reply (PLG-58/PLG-59). A module had no way to
 *     do the same, so device info - the TV's name, its wifiMac, its
 *     PowerState - was simply unreachable from WASM, and with it Wake-on-LAN,
 *     which needs a MAC nothing else produces. That is the gap this closes.
 *
 *   - Four verbs where https_json.h has three, and only `get`. A module
 *     cannot be handed an array of structs, so the read-out is split the way
 *     cap_ssdp_wasm.h splits its hits: `get` runs the fetch and answers how
 *     many of the asked-for paths matched, `select` moves a cursor over the
 *     results, and `value` reads the bytes at the cursor. `why` is the fourth,
 *     for the reason cap_https_wasm.h keeps its own: a screen that says
 *     "unreachable" with no mechanism is the failure https_json_why() exists
 *     to prevent. https_json_post() is NOT bridged - nothing in this tree
 *     posts JSON from a module, and an unused verb is an import slot and a
 *     grant nobody meant to renew (wasmcheck.py refuses a table that publishes
 *     an entry the module does not import). It is four more lines the day a
 *     caller appears.
 *
 *   - `get` carries CAP_WASM_BLOCKS, for the reason cap_https_get does: a
 *     fetch has no fixed bound, the build asyncifies the module for this name
 *     and refuses it if the rewrite did not take (PLG-64/PLG-65).
 *
 *   - The paths ride in as one '|'-separated string after the url, the same
 *     idiom every multi-argument verb in this tree uses. Unlike
 *     cap_https_wasm_post's body, none of these fields can itself contain a
 *     '|': a URL may not, and a JSONPointer path is '/'-separated. So every
 *     field here is split by the same field() and none is taken verbatim.
 *
 *   - Header-only and `static inline`, so https-json gains no dependency on
 *     cap_wasm and an image composed without `wasm` is unchanged. The macro
 *     is spelled CAP_HTTPS_JSON_WASM_HOSTS rather than HTTPS_JSON_WASM_HOSTS
 *     so that one convention covers cap- and plugin-published bridges alike;
 *     wasmcheck.py matches on that prefix.
 */
/* @req PLG-62 */
/* @req PLG-64 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_wasm.h"
#include "cap_wasm_async.h"
#include "https_json.h"
#include "json_stream.h"

/* Eight is json-stream's own ceiling (JSON_STREAM_MAX_PATHS) and there is no
 * reason for this file to invent a smaller one: the cost of a slot is one
 * https_json_value_t, which https_json.h already sizes. native tv_info() asks
 * for four. */
#define CAP_HTTPS_JSON_WASM_PATHS JSON_STREAM_MAX_PATHS

/* One JSONPointer path as a caller spells it - "/device/wifiMac" and the like.
 * json-stream's own key bound is 64 per segment; this is the whole path. */
#define CAP_HTTPS_JSON_WASM_PATH_MAX 96

/* cap_https_wasm.h's own URL bound, for the same reason: native's longest is
 * comfortably under it. */
#define CAP_HTTPS_JSON_WASM_URL_MAX 160

/* Deeper than cap_https_wasm's 6144: this runs a TLS handshake AND drives
 * jsonsl's incremental parser over the whole reply on the same task, where
 * that file only reads bytes into a buffer. Sized above it deliberately
 * rather than by copying the number - an under-sized stack here is a trap the
 * host tier cannot see, and this plugin has already paid for one of those
 * (samsung_tv_wasm.c's MODULE_STACK). */
#define CAP_HTTPS_JSON_WASM_STACK 8192

/* Returned when a module was not built to suspend - the same distinct
 * sentinel cap_https_wasm.h defines, unreachable from a build in this tree
 * because PLG-65 refuses one. */
#define CAP_HTTPS_JSON_WASM_NOT_SUSPENDED (-100)

/* What the job reads, and what it fills in. */
static struct {
    char url[CAP_HTTPS_JSON_WASM_URL_MAX];
    char path[CAP_HTTPS_JSON_WASM_PATHS][CAP_HTTPS_JSON_WASM_PATH_MAX];
    const char *pathv[CAP_HTTPS_JSON_WASM_PATHS];
    size_t n;
} cap_https_json_wasm_s_req;

static https_json_value_t cap_https_json_wasm_s_out[CAP_HTTPS_JSON_WASM_PATHS];
static int      cap_https_json_wasm_s_sel = -1;
static int32_t  cap_https_json_wasm_s_answer;

static cap_wasm_async_t *cap_https_json_wasm_s_job;
static cap_wasm_app_t   *cap_https_json_wasm_s_app;
static uint32_t          cap_https_json_wasm_s_unwind;
static bool              cap_https_json_wasm_s_suspended;
static bool              cap_https_json_wasm_s_resuming;

/* Bumped whenever a job is abandoned, so a `work` still running after a trap
 * or a stop() writes its answer into a file that has already moved on -
 * cap_ws_wasm_s_gen's own comment carries the full argument. */
static uint32_t          cap_https_json_wasm_s_gen;

/* ------------------------------------------------------- argument parsing */

static inline const char *cap_https_json_wasm_field(const char *s, char *out,
                                                    size_t n)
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

/* --------------------------------------------------------------- the job */

static inline void cap_https_json_wasm_work(cap_wasm_async_t *job, void *ctx)
{
    esp_err_t err = https_json_get(cap_https_json_wasm_s_req.url,
                                   cap_https_json_wasm_s_req.pathv,
                                   cap_https_json_wasm_s_out,
                                   cap_https_json_wasm_s_req.n);
    if ((uint32_t) (uintptr_t) ctx != cap_https_json_wasm_s_gen) {
        cap_wasm_async_done(job, false, NULL);
        return;
    }
    if (err == ESP_OK) {
        /* How many of the asked-for paths the document actually carried. A
         * path genuinely absent is not a fetch failure (https_json.h says
         * so), so this is a count and not a verdict - the caller decides
         * whether the ones it needed are among them, by selecting them. */
        int32_t found = 0;
        for (size_t i = 0; i < cap_https_json_wasm_s_req.n; i++) {
            if (cap_https_json_wasm_s_out[i].found) {
                found++;
            }
        }
        cap_https_json_wasm_s_answer = found;
    } else {
        /* esp_err_t is not uniformly positive - ESP_FAIL is -1 - so forcing
         * the sign keeps every failure strictly negative and every count
         * non-negative, which is what a caller needs to tell them apart. */
        int32_t code = (int32_t) err;
        cap_https_json_wasm_s_answer = code < 0 ? code : -code;
    }
    cap_wasm_async_done(job, true, NULL);
}

static inline int32_t cap_https_json_wasm_wait(void)
{
    cap_https_json_wasm_s_app = cap_wasm_current_app();
    cap_https_json_wasm_s_job = cap_wasm_async_start(
        cap_https_json_wasm_s_app, cap_https_json_wasm_work,
        (void *) (uintptr_t) cap_https_json_wasm_s_gen, NULL, NULL,
        CAP_HTTPS_JSON_WASM_STACK);
    if (!cap_https_json_wasm_s_job) {
        return -(int32_t) ESP_ERR_NO_MEM;
    }
    if (!cap_wasm_suspend(cap_https_json_wasm_s_unwind)) {
        /* A module built without --asyncify, which PLG-65 refuses at build
         * time. The job is running and tracked and nothing will ever poll it,
         * so it is abandoned rather than left to write a stale answer. */
        cap_https_json_wasm_s_gen++;
        cap_wasm_async_close(cap_https_json_wasm_s_app,
                             cap_https_json_wasm_s_job);
        cap_https_json_wasm_s_job = NULL;
        return CAP_HTTPS_JSON_WASM_NOT_SUSPENDED;
    }
    cap_https_json_wasm_s_suspended = true;
    return 0;
}

static inline bool cap_https_json_wasm_resumed_here(void)
{
    if (!cap_https_json_wasm_s_resuming) {
        return false;
    }
    cap_https_json_wasm_s_resuming = false;
    cap_wasm_resumed();
    return true;
}

/* ------------------------------------------------------------- the verbs */

/* "url|path|path|..." - at least one path, at most
 * CAP_HTTPS_JSON_WASM_PATHS. The number of asked-for paths the document
 * carried, or a negated esp_err_t. ESP_ERR_INVALID_ARG for no paths at all,
 * answered here rather than by starting a job that could only fail.
 * @req PLG-64 */
static inline int32_t cap_https_json_wasm_get(const char *args)
{
    if (cap_https_json_wasm_resumed_here()) {
        return cap_https_json_wasm_s_answer;
    }
    args = cap_https_json_wasm_field(args, cap_https_json_wasm_s_req.url,
                                     sizeof cap_https_json_wasm_s_req.url);
    size_t n = 0;
    while (*args && n < CAP_HTTPS_JSON_WASM_PATHS) {
        args = cap_https_json_wasm_field(args,
                                         cap_https_json_wasm_s_req.path[n],
                                         CAP_HTTPS_JSON_WASM_PATH_MAX);
        cap_https_json_wasm_s_req.pathv[n] = cap_https_json_wasm_s_req.path[n];
        n++;
    }
    cap_https_json_wasm_s_req.n = n;
    cap_https_json_wasm_s_sel = -1;
    memset(cap_https_json_wasm_s_out, 0, sizeof cap_https_json_wasm_s_out);
    if (n == 0) {
        return -(int32_t) ESP_ERR_INVALID_ARG;
    }
    return cap_https_json_wasm_wait();
}

/* Decimal index into the paths the last get() asked for. The length of that
 * path's value, or -1 when the index is out of range or the document did not
 * carry it - one answer for "nothing to read here" either way, which is what
 * a caller does the same thing about. Not blocking: it moves a cursor over
 * what the fetch already resolved. */
static inline int32_t cap_https_json_wasm_select(const char *args)
{
    int idx = args ? atoi(args) : -1;
    if (idx < 0 || (size_t) idx >= cap_https_json_wasm_s_req.n ||
        !cap_https_json_wasm_s_out[idx].found) {
        cap_https_json_wasm_s_sel = -1;
        return -1;
    }
    cap_https_json_wasm_s_sel = idx;
    return (int32_t) cap_https_json_wasm_s_out[idx].len;
}

static inline int32_t cap_https_json_wasm_copy_out(const char *src, uint32_t n,
                                                   char *buf, uint32_t cap)
{
    if (n + 1 > cap) {
        n = cap ? cap - 1 : 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        buf[i] = src[i];
    }
    if (cap) {
        buf[n] = 0;
    }
    return (int32_t) n;
}

/* The selected value's bytes, truncated to the module's own buffer the way
 * cap_ws_wasm_msg truncates a message. Empty, and 0, with no selection. */
static inline int32_t cap_https_json_wasm_value(char *buf, uint32_t cap)
{
    if (cap_https_json_wasm_s_sel < 0) {
        return cap_https_json_wasm_copy_out("", 0, buf, cap);
    }
    const https_json_value_t *v =
        &cap_https_json_wasm_s_out[cap_https_json_wasm_s_sel];
    return cap_https_json_wasm_copy_out(v->buf, (uint32_t) v->len, buf, cap);
}

/* https_json_why()'s own text, which is cap_https_why()'s - the mechanism a
 * screen shows on failure. Not blocking: it reads a buffer already held. */
static inline int32_t cap_https_json_wasm_why(char *buf, uint32_t cap)
{
    const char *why = https_json_why();
    if (!why) {
        why = "";
    }
    return cap_https_json_wasm_copy_out(why, (uint32_t) strlen(why), buf, cap);
}

/* ------------------------------------------- what the shim has to drive */

/*
 * cap_https_wasm.h's own five, unchanged in meaning: nothing here holds a
 * connection open between calls, so there is no socket to drop on a trap or
 * on the ordinary close - only the in-flight job.
 */

static inline void cap_https_json_wasm_unwind_at(uint32_t data_addr)
{
    cap_https_json_wasm_s_unwind = data_addr;
}

static inline bool cap_https_json_wasm_waiting(void)
{
    return cap_https_json_wasm_s_suspended;
}

static inline bool cap_https_json_wasm_answered(void)
{
    return cap_https_json_wasm_s_suspended
        && cap_wasm_async_poll(cap_https_json_wasm_s_job) != 0;
}

static inline void cap_https_json_wasm_resume(void)
{
    cap_wasm_async_close(cap_https_json_wasm_s_app, cap_https_json_wasm_s_job);
    cap_https_json_wasm_s_job = NULL;
    cap_https_json_wasm_s_suspended = false;
    cap_https_json_wasm_s_resuming = true;
}

static inline void cap_https_json_wasm_clear_inflight(void)
{
    cap_https_json_wasm_s_suspended = false;
    cap_https_json_wasm_s_resuming = false;
    cap_https_json_wasm_s_unwind = 0;
}

/* The module TRAPPED. cap_wasm's fault() has already released the job through
 * cap_wasm_track()'s registry before the trapping call returned, so the
 * pointer is dangling - drop it rather than close it a second time. */
static inline void cap_https_json_wasm_forget(void)
{
    cap_https_json_wasm_s_gen++;
    cap_https_json_wasm_s_job = NULL;
    cap_https_json_wasm_s_app = NULL;
    cap_https_json_wasm_clear_inflight();
}

/* The module is gone the ordinary way - stop() closed it. */
static inline void cap_https_json_wasm_reset(cap_wasm_app_t *app)
{
    cap_https_json_wasm_s_gen++;
    if (cap_https_json_wasm_s_job) {
        cap_wasm_async_close(app, cap_https_json_wasm_s_job);
        cap_https_json_wasm_s_job = NULL;
    }
    cap_https_json_wasm_clear_inflight();
}

/* The four entries a host adds to its table to grant a module `https.json`,
 * and the one CAP_WASM_BLOCKS flag that says the fetch waits. */
#define CAP_HTTPS_JSON_WASM_HOSTS                                              \
    { "https_json_get",    CAP_WASM_HOST_SI | CAP_WASM_BLOCKS,                 \
      (void *) cap_https_json_wasm_get },                                      \
    { "https_json_select", CAP_WASM_HOST_SI,                                   \
      (void *) cap_https_json_wasm_select },                                   \
    { "https_json_value",  CAP_WASM_HOST_BUF,                                  \
      (void *) cap_https_json_wasm_value },                                    \
    { "https_json_why",    CAP_WASM_HOST_BUF,                                  \
      (void *) cap_https_json_wasm_why }
