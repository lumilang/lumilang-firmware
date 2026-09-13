#pragma once
/*
 * `https`, as a WASM-hosted plugin can reach it - the second capability in
 * this tree with a verb that waits (cap_ws_wasm.h's cap_ws_open/recv are the
 * first; a sibling bridge for `ssdp`, PR #568, not yet merged as this is
 * written, is a second worked example of the same shape but is not a file
 * this tree carries yet, so it is not cited here as one).
 *
 * cap_time_wasm.h is the shape this follows and PLG-62 carries the argument
 * for it: the translation lives beside the header it translates, so a shim
 * spends one line on it. cap_ws_wasm.h is the template for the part that is
 * local to this file - a request cannot answer at once, because a TLS
 * handshake has no fixed bound (cap_https.h's own budget is 12s for https,
 * 4s for plain http).
 *
 *   - `cap_https_wasm_get` and `cap_https_wasm_post` both carry
 *     CAP_WASM_BLOCKS, for the reason cap_ws_open does: the build asyncifies
 *     the module for these names and refuses it if the rewrite did not take
 *     (PLG-64/PLG-65).
 *
 *   - The waiting reuses cap_ws_wasm's own protocol (cap_wasm_async_start(),
 *     cap_wasm_suspend(), the generation counter), adapted for a request
 *     that opens and closes its own connection entirely inside
 *     cap_https_get()/cap_https_post(), on cap_wasm_async's own task - unlike
 *     a websocket, there is nothing to hold open between calls, so this file
 *     tracks no resource beyond the job itself, which cap_wasm_async_start()
 *     already tracks against the app.
 *
 *   - Three verbs where cap_https.h has two, because a module's own buffer
 *     is not one cap_wasm's import trampoline can hand a variable-length
 *     result into ahead of time: `get`/`post` run the request and report a
 *     length or a negated failure, and `body` is the read-out that follows,
 *     cap_wasm_text's own idiom (cap_ws_wasm_msg is the existing example).
 *     `why` is a fourth, small enough to be worth the import slot: it is
 *     the one diagnostic string cap_https.h publishes, and a screen showing
 *     "unreachable" with no mechanism is the failure cap_https_why() exists
 *     to prevent (see its own header comment).
 *
 *   - Raw bytes only, and that is not an omission. A module built
 *     `--target=wasm32 -nostdlib` cannot link cJSON or any libc-dependent
 *     parser, so this file does not parse the body it hands back - the same
 *     bound tv_parse_hello already draws in samsung_tv_wasm.c. What a
 *     caller does with the bytes (a substring scan for `"version"`, the way
 *     native's probe_apps() and CMD_LAUNCH already do; tv_soap_value's scan
 *     for soap()) is unchanged by crossing this boundary: neither is JSON
 *     parsing today, and a module can do the same scanning for itself.
 *
 * One request in flight, which is what cap_wasm's single worker already
 * allows. The state below is `static` in a header on purpose - it is
 * per-image, the same way the published import table is.
 */
/* @req PLG-62 */
/* @req PLG-64 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cap_https.h"
#include "cap_wasm.h"
#include "cap_wasm_async.h"

/* A URL this tree's own callers ask for - native's longest is
 * "http://%s:%d/api/v2/applications/%s", comfortably under this. */
#define CAP_HTTPS_WASM_URL_MAX 160

/* "text/xml; charset=\"utf-8\"" is the longest content-type soap() sends
 * today; this is headroom over it, not a measurement of it. */
#define CAP_HTTPS_WASM_CTYPE_MAX 64

/* One "Key: value" line - a SOAPACTION header in practice, native's own
 * hdr[128] for the same field. */
#define CAP_HTTPS_WASM_HDR_MAX 128

/* The POST body a module sends. native's own soap() envelope is built into
 * body[512]; this is headroom over that for a caller that composes a
 * slightly longer one, not a bound this file measured. */
#define CAP_HTTPS_WASM_BODY_ARG_MAX 768

/* The response body read back by cap_https_wasm_body(). native's own
 * buffers for the same two call sites (soap()'s reply[1024],
 * probe_apps()'s body[512]) are both under this. A response cap_https_get/
 * post refuse as ESP_ERR_INVALID_SIZE never reaches this buffer at all - see
 * cap_https.h's own contract - so this is a working size, not a truncation
 * point a caller is expected to hit in practice. */
#define CAP_HTTPS_WASM_BODY_MAX 1024

/* cap_https_why()'s own buffer is 80 bytes (cap_https.c); this is headroom
 * over that for the copy, not a second measurement of it. */
#define CAP_HTTPS_WASM_WHY_MAX 96

/* The blocking half runs on its own task, and the deepest thing it does is
 * a TLS handshake - cap_ws_wasm.h's own CAP_WS_WASM_STACK is the sizing
 * precedent for that same depth. */
#define CAP_HTTPS_WASM_STACK 6144

/* Returned by a verb whose module was not built to suspend - the same
 * distinct sentinel cap_ws_wasm.h defines for its own verbs, and for the
 * same reason: PLG-65 makes it unreachable from a build in this tree. */
#define CAP_HTTPS_WASM_NOT_SUSPENDED (-100)

/* What the get/post job reads. Only one of the two is ever in flight, so one
 * struct covers both; a GET leaves content_type/header/body empty and
 * cap_https_wasm_get_work() never reads them. */
static struct {
    char url[CAP_HTTPS_WASM_URL_MAX];
    char content_type[CAP_HTTPS_WASM_CTYPE_MAX];
    char header[CAP_HTTPS_WASM_HDR_MAX];
    char body[CAP_HTTPS_WASM_BODY_ARG_MAX];
} cap_https_wasm_s_req;

static char   cap_https_wasm_s_resp[CAP_HTTPS_WASM_BODY_MAX];
static size_t cap_https_wasm_s_resp_len;
static int32_t cap_https_wasm_s_answer;

static cap_wasm_async_t *cap_https_wasm_s_job;
static cap_wasm_app_t   *cap_https_wasm_s_app;
static uint32_t          cap_https_wasm_s_unwind;
static bool              cap_https_wasm_s_suspended;
static bool              cap_https_wasm_s_resuming;

/* Bumped whenever a job is abandoned, so a `work` still running after a trap
 * or a stop() writes its answer into a file that has already moved on to a
 * new request - cap_ws_wasm_s_gen's own comment carries the full argument.
 * Simpler here than there: this file never holds a connection open for a
 * trap to also have to close, only the job itself. */
static uint32_t          cap_https_wasm_s_gen;

/* ------------------------------------------------------- argument parsing */

/* "field|field|...", split on '|' - the same separator and the same shape
 * cap_ws_wasm_field uses for its own multi-field verbs. This always stops at
 * the first '|', so it is only ever called on a field that cannot itself
 * hold one; cap_https_wasm_post() below does not call it a fourth time for
 * `body`, which can (see that verb's own comment). */
static inline const char *cap_https_wasm_field(const char *s, char *out, size_t n)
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

/* Forces every failure strictly negative regardless of the sign the real
 * capability's own esp_err_t happened to carry - ESP_FAIL is -1, everything
 * else cap_https_get/post can answer is positive, and a plain negation would
 * turn ESP_FAIL into +1, indistinguishable from a one-byte body. */
static inline int32_t cap_https_wasm_negate(esp_err_t err)
{
    int32_t code = (int32_t) err;
    return code < 0 ? code : -code;
}

/* What get_work() and post_work() both do with the esp_err_t cap_https_get()/
 * post() handed back, once a stale (abandoned) answer has already been ruled
 * out - the only thing that differs between the two verbs is which of those
 * two functions produced `err`/`len`. */
static inline void cap_https_wasm_land(cap_wasm_async_t *job, uint32_t gen,
                                       esp_err_t err, size_t len)
{
    if (gen != cap_https_wasm_s_gen) {
        cap_wasm_async_done(job, false, NULL);
        return;
    }
    if (err == ESP_OK) {
        cap_https_wasm_s_resp_len = len;
        cap_https_wasm_s_answer = (int32_t) len;
    } else {
        cap_https_wasm_s_resp_len = 0;
        cap_https_wasm_s_answer = cap_https_wasm_negate(err);
    }
    cap_wasm_async_done(job, true, NULL);
}

static inline void cap_https_wasm_get_work(cap_wasm_async_t *job, void *ctx)
{
    size_t len = 0;
    esp_err_t err = cap_https_get(cap_https_wasm_s_req.url, cap_https_wasm_s_resp,
                                  sizeof cap_https_wasm_s_resp, &len);
    cap_https_wasm_land(job, (uint32_t) (uintptr_t) ctx, err, len);
}

static inline void cap_https_wasm_post_work(cap_wasm_async_t *job, void *ctx)
{
    size_t len = 0;
    esp_err_t err = cap_https_post(cap_https_wasm_s_req.url,
                                   cap_https_wasm_s_req.content_type,
                                   cap_https_wasm_s_req.header,
                                   cap_https_wasm_s_req.body,
                                   cap_https_wasm_s_resp,
                                   sizeof cap_https_wasm_s_resp, &len);
    cap_https_wasm_land(job, (uint32_t) (uintptr_t) ctx, err, len);
}

/* Hand `work` to its own task and unwind the module out of this call. */
static inline int32_t cap_https_wasm_wait(cap_wasm_async_work_fn work)
{
    cap_https_wasm_s_app = cap_wasm_current_app();
    cap_https_wasm_s_job = cap_wasm_async_start(
        cap_https_wasm_s_app, work, (void *) (uintptr_t) cap_https_wasm_s_gen,
        NULL, NULL, CAP_HTTPS_WASM_STACK);
    if (!cap_https_wasm_s_job) {
        return -(int32_t) ESP_ERR_NO_MEM;
    }
    if (!cap_wasm_suspend(cap_https_wasm_s_unwind)) {
        /* A module built without --asyncify, which PLG-65 refuses at build
         * time. The job is running and tracked and nothing will ever poll
         * it, so it is abandoned here rather than left to write a stale
         * answer after the caller has moved on. */
        cap_https_wasm_s_gen++;
        cap_wasm_async_close(cap_https_wasm_s_app, cap_https_wasm_s_job);
        cap_https_wasm_s_job = NULL;
        return CAP_HTTPS_WASM_NOT_SUSPENDED;
    }
    cap_https_wasm_s_suspended = true;
    return 0;
}

static inline bool cap_https_wasm_resumed_here(void)
{
    if (!cap_https_wasm_s_resuming) {
        return false;
    }
    cap_https_wasm_s_resuming = false;
    cap_wasm_resumed();
    return true;
}

/* ---------------------------------------------------------------- the verbs */

/* `args` is the URL, directly - cap_https_get() has no caller-supplied
 * timeout, so there is nothing else for a caller to send. The response
 * length on success, or the negated cap_https_get() esp_err_t on refusal.
 * @req PLG-64 */
static inline int32_t cap_https_wasm_get(const char *args)
{
    if (cap_https_wasm_resumed_here()) {
        return cap_https_wasm_s_answer;
    }
    snprintf(cap_https_wasm_s_req.url, sizeof cap_https_wasm_s_req.url, "%s",
             args ? args : "");
    return cap_https_wasm_wait(cap_https_wasm_get_work);
}

/* "url|content_type|extra_header_or_empty|body" - body last, since it is the
 * field most likely to carry unpredictable bytes, including a literal '|'
 * a SOAP envelope or a JSON payload has no reason not to contain. That is
 * why body is copied straight from what `args` points to after the third
 * split, rather than through cap_https_wasm_field() a fourth time: this
 * file's own field() always stops at the first '|' it sees, wherever that
 * is, so applying it to the one field that must survive an embedded '|'
 * intact would be exactly the bug it exists to avoid elsewhere. An empty
 * extra_header field reaches cap_https_post() as "" rather than NULL, which
 * cap_https.c's own apply_extra_header() already treats identically -
 * strchr() finds no ':' in an empty string and applies nothing, the same as
 * a NULL argument. Same return convention as get(). @req PLG-64 */
static inline int32_t cap_https_wasm_post(const char *args)
{
    if (cap_https_wasm_resumed_here()) {
        return cap_https_wasm_s_answer;
    }
    args = cap_https_wasm_field(args, cap_https_wasm_s_req.url,
                                sizeof cap_https_wasm_s_req.url);
    args = cap_https_wasm_field(args, cap_https_wasm_s_req.content_type,
                                sizeof cap_https_wasm_s_req.content_type);
    args = cap_https_wasm_field(args, cap_https_wasm_s_req.header,
                                sizeof cap_https_wasm_s_req.header);
    snprintf(cap_https_wasm_s_req.body, sizeof cap_https_wasm_s_req.body, "%s",
             args);
    return cap_https_wasm_wait(cap_https_wasm_post_work);
}

/* Both BUF verbs below truncate a source span to fit a module's own buffer
 * the way cap_ws_wasm_msg truncates its own message - one copy of that
 * shape, not one per verb. */
static inline int32_t cap_https_wasm_copy_out(const char *src, uint32_t n,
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

/* The body of whichever of get()/post() last succeeded. Empty after a call
 * that failed - the failure code from get()/post() is the thing to check,
 * not this. */
static inline int32_t cap_https_wasm_body(char *buf, uint32_t cap)
{
    return cap_https_wasm_copy_out(cap_https_wasm_s_resp,
                                   (uint32_t) cap_https_wasm_s_resp_len, buf, cap);
}

/* cap_https_why()'s own text - the mechanism a screen would show on
 * failure, not the noun at the other end (cap_https.h's own header says
 * why the split is drawn there). Not blocking: it reads a buffer the
 * capability already holds. */
static inline int32_t cap_https_wasm_why(char *buf, uint32_t cap)
{
    const char *why = cap_https_why();
    if (!why) {
        why = "";
    }
    return cap_https_wasm_copy_out(why, (uint32_t) strlen(why), buf, cap);
}

/* ------------------------------------------- what the shim has to drive */

/*
 * cap_ws_wasm.h's own four, adapted: nothing here holds a connection open
 * between calls, so there is no socket to drop on trap or on the ordinary
 * close - only the in-flight job, if a trap or a stop() lands mid-request.
 */

static inline void cap_https_wasm_unwind_at(uint32_t data_addr)
{
    cap_https_wasm_s_unwind = data_addr;
}

static inline bool cap_https_wasm_waiting(void)
{
    return cap_https_wasm_s_suspended;
}

static inline bool cap_https_wasm_answered(void)
{
    return cap_https_wasm_s_suspended
        && cap_wasm_async_poll(cap_https_wasm_s_job) != 0;
}

static inline void cap_https_wasm_resume(void)
{
    cap_wasm_async_close(cap_https_wasm_s_app, cap_https_wasm_s_job);
    cap_https_wasm_s_job = NULL;
    cap_https_wasm_s_suspended = false;
    cap_https_wasm_s_resuming = true;
}

static inline void cap_https_wasm_clear_inflight(void)
{
    cap_https_wasm_s_suspended = false;
    cap_https_wasm_s_resuming = false;
    cap_https_wasm_s_unwind = 0;
}

/* The module TRAPPED. cap_wasm's fault() has already released the job
 * through cap_wasm_track()'s registry before the call that trapped
 * returned, so the pointer is dangling - drop it rather than close it a
 * second time. */
static inline void cap_https_wasm_forget(void)
{
    cap_https_wasm_s_gen++;
    cap_https_wasm_s_job = NULL;
    cap_https_wasm_s_app = NULL;
    cap_https_wasm_clear_inflight();
}

/* The module is gone the ordinary way - stop() closed it. */
static inline void cap_https_wasm_reset(cap_wasm_app_t *app)
{
    cap_https_wasm_s_gen++;
    if (cap_https_wasm_s_job) {
        cap_wasm_async_close(app, cap_https_wasm_s_job);
        cap_https_wasm_s_job = NULL;
    }
    cap_https_wasm_clear_inflight();
}

/* The four entries a host adds to its table to grant a module `https`, and
 * the two CAP_WASM_BLOCKS flags that say get/post wait. */
#define CAP_HTTPS_WASM_HOSTS                                               \
    { "cap_https_get",  CAP_WASM_HOST_SI | CAP_WASM_BLOCKS,                \
      (void *) cap_https_wasm_get },                                       \
    { "cap_https_post", CAP_WASM_HOST_SI | CAP_WASM_BLOCKS,                \
      (void *) cap_https_wasm_post },                                      \
    { "cap_https_body", CAP_WASM_HOST_BUF, (void *) cap_https_wasm_body }, \
    { "cap_https_why",  CAP_WASM_HOST_BUF, (void *) cap_https_wasm_why }
