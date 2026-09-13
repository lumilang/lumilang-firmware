#pragma once
/*
 * `websocket`, as a WASM-hosted plugin can reach it - and the first
 * capability in this tree with a verb that waits.
 *
 * cap_time_wasm.h is the shape this follows and PLG-62 carries the argument
 * for it: the translation from a capability's C functions to the five shapes
 * cap_wasm.h's import table can carry lives beside the capability's own
 * header, so a shim spends one line on it. What is local to this file is
 * everything that follows from `websocket` being the first capability whose
 * verbs cannot answer at once.
 *
 *   - `cap_ws_open` and `cap_ws_recv` carry CAP_WASM_BLOCKS. A TLS handshake
 *     has no fixed bound and a `recv` is a wait by construction, so running
 *     either on cap_wasm's worker holds the UI task behind it for as long as
 *     the far end takes. The flag is the only thing anywhere that says so:
 *     the build reads it off these entries and asyncifies the module for
 *     exactly these two names (PLG-64), and refuses the module if the rewrite
 *     did not take (PLG-65).
 *
 *   - `cap_ws_send` and `cap_ws_close` do not carry it. `send` writes into an
 *     open socket with no select and no timeout; `close` bounds itself at
 *     4 x 200 ms inside cap_ws.c. Both are short enough to answer from the
 *     worker, and declaring a verb blocking that does not wait would
 *     instrument every function that can reach it for nothing.
 *
 *   - The waiting itself is not done here either. A host function is plain C
 *     on cap_wasm's one worker thread, so this hands the blocking half to
 *     cap_wasm_async's own task, calls cap_wasm_suspend(), and returns; the
 *     module is not resident while the TV thinks. What comes back is read on
 *     the way in during the rewind, when asyncify replays the call stack down
 *     to the same call site and the verb is entered a second time.
 *
 *   - Three verbs where cap_ws.h has one. CAP_WASM_HOST_SI is one string in
 *     and an int out, and CAP_WASM_HOST_BUF is a buffer out with nothing in,
 *     so an `open` that also reports the certificate it saw, and a `recv`
 *     that also hands back the bytes, are each two entries: the verb that
 *     waits and the read-out that follows it. That is cap_wasm_text's own
 *     idiom rather than a new one, and it keeps every entry a concrete named
 *     function rather than one opcode-dispatch import - which cap_wasm.h
 *     refuses for the reason that the import list is the permission model.
 *
 * One connection and one call in flight, which is what cap_ws.h's own shape
 * and cap_wasm's single worker already allow between them. The state below is
 * `static` in a header on purpose: it is per-image, the same way the
 * published import table is, and cap_wasm_host() already makes two hosted
 * plugins in one image a thing that does not work (PLG-62's last accept).
 */
/* @req PLG-62 */
/* @req PLG-64 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cap_wasm.h"
#include "cap_wasm_async.h"
#include "cap_ws.h"

/* A text message the TV can send in one frame. samsung_tv.c's own buffer for
 * the same messages is 1024; a longer one is truncated by cap_ws_recv, which
 * is what it already does for a linked plugin. */
#define CAP_WS_WASM_MSG_MAX 1024

/* The blocking half runs on its own task, and all it does is one cap_ws call.
 * cap_ws's own TLS path is the deep one and it is reached from here. */
#define CAP_WS_WASM_STACK 6144

/* Returned by a verb whose module was not built to suspend, so
 * cap_wasm_suspend() refused. PLG-65 makes that unreachable from a build in
 * this tree; it is a distinct value rather than an error code of cap_ws's so
 * that if it ever is seen, what it means is not "the TV refused". */
#define CAP_WS_WASM_NOT_SUSPENDED (-100)

/* Everything one connection needs, and nothing that outlives it. */
static cap_ws_t         *cap_ws_wasm_s_ws;
static cap_wasm_async_t *cap_ws_wasm_s_job;
/* The app whose export was executing when the verb suspended. Kept because
 * cap_wasm_current_app() answers only for the length of a call, and the shim
 * releases the job from its own tick() - which is outside one. */
static cap_wasm_app_t   *cap_ws_wasm_s_app;
static uint32_t          cap_ws_wasm_s_unwind;
static bool              cap_ws_wasm_s_suspended;
static bool              cap_ws_wasm_s_resuming;
static int32_t           cap_ws_wasm_s_answer;
static uint8_t           cap_ws_wasm_s_seen[32];
static char              cap_ws_wasm_s_msg[CAP_WS_WASM_MSG_MAX];
static int32_t           cap_ws_wasm_s_msg_len;

/* Bumped whenever a job is abandoned. cap_wasm_async_close() marks a running
 * job abandoned and returns without joining its task, so `work` can still be
 * inside cap_ws_open() when the screen changes hands - and it would otherwise
 * write a live connection into this file behind a teardown that has already
 * finished. Every `work` carries the generation it started under and writes
 * nothing if it no longer matches; the socket it opened is closed on its own
 * task instead, because at that moment its stack holds the only pointer to
 * it.
 *
 * What this does not close is a few instructions wide and it is named rather
 * than hidden: a `work` that reads the generation just before the bump can
 * still publish, and if it does so after the teardown has read
 * cap_ws_wasm_s_ws, that one socket is leaked until reboot. Closing it
 * properly needs cap_wasm_async to be able to JOIN a job rather than only
 * abandon it, which cap_wasm_async.h does not offer. */
static uint32_t          cap_ws_wasm_s_gen;

/* What the open job reads. Copied out of the module's argument before the job
 * starts, because the module's memory is not this task's to read. */
static struct {
    char    host[48];
    char    path[224];
    int     port;
    int     timeout_ms;
    bool    tls;
    bool    has_pin;
    uint8_t pin[32];
} cap_ws_wasm_s_open;

static int cap_ws_wasm_s_recv_ms;

/* ------------------------------------------------------- argument parsing */

/* The verbs take one string, so several arguments arrive as one. '|' is the
 * separator and `path` is last, so a path holding anything - a base64 name, a
 * token - cannot be mistaken for another field.
 *
 * Zero-fills the rest of `out` rather than writing only the terminator at
 * `out[w]`: cap_ws_wasm_unhex() below reads a fixed-size window of `pin`
 * regardless of where this terminator landed, so an `args` field shorter
 * than that window used to leave the tail of `pin` uninitialised stack
 * memory for that read - real, found by clang-tidy's
 * clang-analyzer-core.CallAndMessage under PLG-90 - rather than the
 * intended "reads a `\0`, nib() refuses it" bound. */
static inline const char *cap_ws_wasm_field(const char *s, char *out, size_t n)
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

/* This header is compiled host-side (cap_ws.c, samsung_tv_wasm.c), where libc
 * is already linked - unlike chan.c's own field()/put_str(), which are
 * -nostdlib wasm32 and cannot reach for one. */
static inline int cap_ws_wasm_int(const char *s)
{
    return atoi(s);
}

static inline int cap_ws_wasm_nib(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 64 hex characters to 32 bytes. False for anything else, including the empty
 * string a caller sends when it has no pin. */
static inline bool cap_ws_wasm_unhex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int hi = cap_ws_wasm_nib(s[i * 2]), lo = cap_ws_wasm_nib(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t) ((hi << 4) | lo);
    }
    return s[n * 2] == 0;
}

/* --------------------------------------------------------- the connection */

/* cap_wasm releases what a capability opened on a module's behalf when the
 * module closes or traps, because a module that has just faulted cannot be
 * asked to close anything itself. That only happens for what was handed to
 * cap_wasm_track(), so the socket is handed over the moment it exists and
 * taken back the moment this file closes it deliberately. */
static inline void cap_ws_wasm_release(void *resource)
{
    cap_ws_t *ws = (cap_ws_t *) resource;
    if (ws == cap_ws_wasm_s_ws) {
        cap_ws_wasm_s_ws = NULL;
    }
    cap_ws_close(ws);
}

/* Close what is open, if anything, without leaving cap_wasm holding a pointer
 * to it. `app` because this is reached both from inside a call, where
 * cap_wasm_current_app() would answer, and from the shim's stop(), where it
 * would not. */
static inline void cap_ws_wasm_drop(cap_wasm_app_t *app)
{
    if (!cap_ws_wasm_s_ws) {
        return;
    }
    cap_ws_t *ws = cap_ws_wasm_s_ws;
    cap_ws_wasm_s_ws = NULL;
    cap_wasm_untrack(app, ws);
    cap_ws_close(ws);
}

/* ------------------------------------------------------------- the waiting */

/* Both jobs write their answer and then call cap_wasm_async_done(), which
 * takes the job's mutex; a poll takes the same one. So the answer a poll
 * reports as ready is an answer this task can read, without a second lock of
 * this file's own. */
static inline void cap_ws_wasm_open_work(cap_wasm_async_t *job, void *ctx)
{
    uint32_t gen = (uint32_t) (uintptr_t) ctx;
    cap_ws_err_t why = CAP_WS_UNREACHABLE;
    cap_ws_t *ws = cap_ws_open(cap_ws_wasm_s_open.host, cap_ws_wasm_s_open.port,
                               cap_ws_wasm_s_open.path, cap_ws_wasm_s_open.tls,
                               cap_ws_wasm_s_open.has_pin ? cap_ws_wasm_s_open.pin
                                                          : NULL,
                               cap_ws_wasm_s_seen, cap_ws_wasm_s_open.timeout_ms,
                               &why);
    if (gen != cap_ws_wasm_s_gen) {
        if (ws) {
            cap_ws_close(ws);
        }
        cap_wasm_async_done(job, false, NULL);
        return;
    }
    cap_ws_wasm_s_ws = ws;
    /* A handle, or the reason there is none, negated so one int carries both.
     * CAP_WS_OK is 0 and cannot be a failure, so a capability that somehow
     * reported one is reported as REFUSED rather than as success. */
    cap_ws_wasm_s_answer = ws ? 1 : -(int32_t) (why ? why : CAP_WS_REFUSED);
    cap_wasm_async_done(job, true, NULL);
}

/* A recv opens nothing, so an abandoned one has nothing to close - but it must
 * still not write into a buffer a new instance is already using.
 *
 * The generation check below only gates the ANSWER, the same as open_work's
 * does - it says nothing about the call this task is blocked inside right
 * now. cap_ws_recv() below reads cap_ws_wasm_s_ws once and can then be
 * blocked on it for the whole of cap_ws_wasm_s_recv_ms; if the module traps
 * or the screen changes hands during that window, cap_ws_wasm_drop() (from
 * reset()) or cap_wasm's own fault teardown (through cap_ws_wasm_release())
 * closes and frees that same cap_ws_t while this task can still be inside
 * cap_ws_recv() touching it. Abandoning the job does not stop that - only
 * joining its task would, which cap_wasm_async.h cannot do (the same gap
 * cap_ws_wasm_s_gen's own comment names for cap_ws_open()). The window here
 * is wider than that one - bounded by the verb's own timeout rather than a
 * few instructions - and it is named rather than fixed for the same reason:
 * the fix is cap_wasm_async gaining a join, not a plugin-local workaround. */
static inline void cap_ws_wasm_recv_work(cap_wasm_async_t *job, void *ctx)
{
    uint32_t gen = (uint32_t) (uintptr_t) ctx;
    int n = cap_ws_recv(cap_ws_wasm_s_ws, cap_ws_wasm_s_msg,
                        sizeof cap_ws_wasm_s_msg, cap_ws_wasm_s_recv_ms);
    if (gen != cap_ws_wasm_s_gen) {
        cap_wasm_async_done(job, false, NULL);
        return;
    }
    cap_ws_wasm_s_msg_len = n > 0 ? n : 0;
    cap_ws_wasm_s_answer = n;
    cap_wasm_async_done(job, true, NULL);
}

/* Hand `work` to its own task and unwind the module out of this call. The
 * value returned from here is never read by the module: the frames that would
 * have read it are being spilled into the module's own unwind buffer. */
static inline int32_t cap_ws_wasm_wait(cap_wasm_async_work_fn work)
{
    cap_ws_wasm_s_app = cap_wasm_current_app();
    cap_ws_wasm_s_job = cap_wasm_async_start(cap_ws_wasm_s_app, work,
                                             (void *) (uintptr_t) cap_ws_wasm_s_gen,
                                             NULL, NULL, CAP_WS_WASM_STACK);
    if (!cap_ws_wasm_s_job) {
        return -(int32_t) CAP_WS_REFUSED;
    }
    if (!cap_wasm_suspend(cap_ws_wasm_s_unwind)) {
        /* A module built without --asyncify, which PLG-65 refuses at build
         * time. The job is running and tracked and nothing will ever poll it,
         * because there is no rewind for it to answer on - so it is abandoned
         * here rather than left to write a live handle into this file after
         * the caller has been told the call failed and moved on. */
        cap_ws_wasm_s_gen++;
        cap_wasm_async_close(cap_ws_wasm_s_app, cap_ws_wasm_s_job);
        cap_ws_wasm_s_job = NULL;
        return CAP_WS_WASM_NOT_SUSPENDED;
    }
    cap_ws_wasm_s_suspended = true;
    return 0;
}

/* The other half of every blocking verb below: the entry that happens during
 * the rewind, when asyncify replays the call stack down to the same call site.
 * True when this is that entry, and the answer goes back as the value of the
 * call the module made however long ago. */
static inline bool cap_ws_wasm_resumed_here(void)
{
    if (!cap_ws_wasm_s_resuming) {
        return false;
    }
    cap_ws_wasm_s_resuming = false;
    cap_wasm_resumed();
    return true;
}

/* ---------------------------------------------------------------- the verbs */

/* "host|port|tls|pin-hex-or-empty|timeout_ms|path". 1 with the connection
 * open, or the negated cap_ws_err_t that says why not - which is the decision
 * a module makes for itself: samsung-tv's TLS-to-plain downgrade turns on
 * UNREACHABLE and on nothing else. @req PLG-64 */
static inline int32_t cap_ws_wasm_open(const char *args)
{
    if (cap_ws_wasm_resumed_here()) {
        if (cap_ws_wasm_s_answer > 0
            && cap_wasm_track(cap_wasm_current_app(), cap_ws_wasm_s_ws,
                              cap_ws_wasm_release) != ESP_OK) {
            /* An app's two slots are this connection and the call in flight,
             * and the job that just answered gave its slot back before this
             * ran, so there is room by construction. If there is not,
             * something else took it - and a socket cap_wasm cannot release on
             * a trap is worse than no socket, so this refuses rather than
             * handing the module a connection nothing owns. */
            cap_ws_wasm_drop(cap_wasm_current_app());
            return -(int32_t) CAP_WS_REFUSED;
        }
        return cap_ws_wasm_s_answer;
    }
    char buf[16];
    args = cap_ws_wasm_field(args, cap_ws_wasm_s_open.host,
                             sizeof cap_ws_wasm_s_open.host);
    args = cap_ws_wasm_field(args, buf, sizeof buf);
    cap_ws_wasm_s_open.port = cap_ws_wasm_int(buf);
    args = cap_ws_wasm_field(args, buf, sizeof buf);
    cap_ws_wasm_s_open.tls = buf[0] == '1';
    char pin[80];
    args = cap_ws_wasm_field(args, pin, sizeof pin);
    cap_ws_wasm_s_open.has_pin = cap_ws_wasm_unhex(pin, cap_ws_wasm_s_open.pin,
                                                   sizeof cap_ws_wasm_s_open.pin);
    args = cap_ws_wasm_field(args, buf, sizeof buf);
    cap_ws_wasm_s_open.timeout_ms = cap_ws_wasm_int(buf);
    cap_ws_wasm_field(args, cap_ws_wasm_s_open.path,
                      sizeof cap_ws_wasm_s_open.path);

    /* A module that opens twice without closing gets the same treatment
     * samsung_tv.c's chan_open() gives itself: the old connection goes
     * first, so the one resource slot is free for the new one - which is not
     * a nicety here, because cap_wasm allows an app two resources and the job
     * about to start is the other one. */
    cap_ws_wasm_drop(cap_wasm_current_app());
    for (size_t i = 0; i < sizeof cap_ws_wasm_s_seen; i++) {
        cap_ws_wasm_s_seen[i] = 0;
    }
    return cap_ws_wasm_wait(cap_ws_wasm_open_work);
}

/* The fingerprint the peer presented on the last open, always 64 hex
 * characters: cap_ws_wasm_s_seen is zeroed at every open and only a TLS
 * handshake's certificate ever overwrites it, so a plain channel reads back
 * as 64 zeros rather than an empty string. A caller that needs to tell "no
 * certificate" apart from "one that happens to hash to all zero bytes" needs
 * its own record of which channel kind this was - which is what cap_ws.h's
 * first-use rule stores a pin against, and not this buffer's job to say. */
static inline int32_t cap_ws_wasm_seen(char *buf, uint32_t cap)
{
    static const char HEX[] = "0123456789abcdef";
    uint32_t w = 0;
    for (size_t i = 0; i < sizeof cap_ws_wasm_s_seen && w + 2 < cap; i++) {
        buf[w++] = HEX[cap_ws_wasm_s_seen[i] >> 4];
        buf[w++] = HEX[cap_ws_wasm_s_seen[i] & 15];
    }
    buf[w] = 0;
    return (int32_t) w;
}

/* One text message out. 0 sent, -1 when the connection is gone - cap_ws.h's
 * own answer, and not a wait: see the header comment. */
static inline int32_t cap_ws_wasm_send(const char *text)
{
    if (!cap_ws_wasm_s_ws) {
        return -1;
    }
    return (int32_t) cap_ws_send(cap_ws_wasm_s_ws, text);
}

/* "timeout_ms". The length of the message that arrived, 0 if none did in
 * time, -1 if the peer closed. The bytes follow from cap_ws_msg. @req PLG-64 */
static inline int32_t cap_ws_wasm_recv(const char *args)
{
    if (cap_ws_wasm_resumed_here()) {
        return cap_ws_wasm_s_answer;
    }
    if (!cap_ws_wasm_s_ws) {
        return -1;
    }
    cap_ws_wasm_s_recv_ms = cap_ws_wasm_int(args);
    cap_ws_wasm_s_msg_len = 0;
    return cap_ws_wasm_wait(cap_ws_wasm_recv_work);
}

/* The last message, truncated to fit the module's own buffer the way
 * cap_wasm_text truncates a document. */
static inline int32_t cap_ws_wasm_msg(char *buf, uint32_t cap)
{
    uint32_t n = (uint32_t) cap_ws_wasm_s_msg_len;
    if (n + 1 > cap) {
        n = cap ? cap - 1 : 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        buf[i] = cap_ws_wasm_s_msg[i];
    }
    if (cap) {
        buf[n] = 0;
    }
    return (int32_t) n;
}

/* Always 0: cap_ws_close() cannot fail and a module closing a connection it
 * does not have is not an error, it is the idempotent close samsung_tv.c's
 * own chan_close() is. */
static inline int32_t cap_ws_wasm_close(void)
{
    cap_ws_wasm_drop(cap_wasm_current_app());
    return 0;
}

/* ------------------------------------------- what the shim has to drive */

/*
 * A capability cannot rewind a module: asyncify_start_rewind is an export and
 * calling an export is the plugin's business, not a capability's. So these
 * four are what a shim hosting a module that reaches this capability calls,
 * and they are the whole of it.
 */

/* The module's asyncify descriptor, read once out of the module's own export
 * after it opens. Nothing suspends before this is set. */
static inline void cap_ws_wasm_unwind_at(uint32_t data_addr)
{
    cap_ws_wasm_s_unwind = data_addr;
}

/* A verb is waiting and the module is unwound. */
static inline bool cap_ws_wasm_waiting(void)
{
    return cap_ws_wasm_s_suspended;
}

/* Its answer has arrived. Polled from the shim's tick(), which is a different
 * task from the one the job runs on and from cap_wasm's worker;
 * cap_wasm_async_poll() takes the job's own mutex, so all three are safe. */
static inline bool cap_ws_wasm_answered(void)
{
    return cap_ws_wasm_s_suspended && cap_wasm_async_poll(cap_ws_wasm_s_job) != 0;
}

/* Arm the rewind: the next entry into the verb is the one that answers. The
 * shim calls this, then asyncify_start_rewind, then the export again. */
static inline void cap_ws_wasm_resume(void)
{
    cap_wasm_async_close(cap_ws_wasm_s_app, cap_ws_wasm_s_job);
    cap_ws_wasm_s_job = NULL;
    cap_ws_wasm_s_suspended = false;
    cap_ws_wasm_s_resuming = true;
}

/* The four flags every full teardown clears, whether the module trapped or
 * was closed the ordinary way - forget() and reset() differ only in what they
 * do to the job and the socket first, not in this. */
static inline void cap_ws_wasm_clear_inflight(void)
{
    cap_ws_wasm_s_suspended = false;
    cap_ws_wasm_s_resuming = false;
    cap_ws_wasm_s_msg_len = 0;
    cap_ws_wasm_s_unwind = 0;
}

/* The module TRAPPED. cap_wasm's fault() has already run release_resources()
 * before the call that trapped returned, so the job struct is freed and the
 * connection is closed; every pointer here is dangling and the only safe thing
 * to do with one is drop it. Calling cap_wasm_async_close() or cap_ws_close()
 * on this path would be a second release of memory the runtime has already
 * given back.
 *
 * The generation still moves, because a `work` abandoned by that same fault is
 * still running and must not publish into a file that has just been cleared. */
static inline void cap_ws_wasm_forget(void)
{
    cap_ws_wasm_s_gen++;
    cap_ws_wasm_s_job = NULL;
    cap_ws_wasm_s_ws = NULL;
    cap_ws_wasm_s_app = NULL;
    cap_ws_wasm_clear_inflight();
}

/* The module is gone the ordinary way - stop() closed it. Everything describing
 * a call IN FLIGHT is cleared, for asyncify-probe's stop()'s reason: coming
 * back with `resuming` still set would answer a call nobody made. The
 * connection goes too, because the instance that owned it is gone. */
static inline void cap_ws_wasm_reset(cap_wasm_app_t *app)
{
    /* Before anything is abandoned, so a `work` still running reads the new
     * generation and publishes nothing. */
    cap_ws_wasm_s_gen++;
    if (cap_ws_wasm_s_job) {
        cap_wasm_async_close(app, cap_ws_wasm_s_job);
        cap_ws_wasm_s_job = NULL;
    }
    cap_ws_wasm_drop(app);
    cap_ws_wasm_clear_inflight();
}

/* The six entries a host adds to its table to grant a module `websocket`, and
 * the two CAP_WASM_BLOCKS flags that are the only declaration anywhere that
 * two of them wait. */
#define CAP_WS_WASM_HOSTS                                                      \
    { "cap_ws_open",  CAP_WASM_HOST_SI | CAP_WASM_BLOCKS,                      \
      (void *) cap_ws_wasm_open },                                             \
    { "cap_ws_seen",  CAP_WASM_HOST_BUF, (void *) cap_ws_wasm_seen },          \
    { "cap_ws_send",  CAP_WASM_HOST_SI,  (void *) cap_ws_wasm_send },          \
    { "cap_ws_recv",  CAP_WASM_HOST_SI | CAP_WASM_BLOCKS,                      \
      (void *) cap_ws_wasm_recv },                                             \
    { "cap_ws_msg",   CAP_WASM_HOST_BUF, (void *) cap_ws_wasm_msg },           \
    { "cap_ws_close", CAP_WASM_HOST_I,   (void *) cap_ws_wasm_close }
