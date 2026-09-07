#pragma once
/*
 * A bounded, task-owned blocking capability call, polled from a module's own
 * tick() instead of blocking cap_wasm's shared worker.
 *
 * PLG-38's other three shapes (I/SI/BUF) are enough for a call that answers
 * quickly: tcp/ssdp/wol/keep all return within a caller-chosen, short
 * timeout, so calling them straight from a host function costs the shared
 * worker (and the UI task waiting on it, per cap_wasm.c's own header) at most
 * that timeout. https and websocket do not fit that: a TLS handshake has no
 * fixed bound and a websocket connection is held open indefinitely, so
 * calling either synchronously from inside a module's call would stall the
 * panel for as long as the far end takes to answer.
 *
 * This is the shape that avoids it. `cap_wasm_async_start()` hands the
 * blocking half to its own task and returns immediately; the module learns
 * the answer by polling `cap_wasm_async_poll()` from tick(), the same way it
 * already learns of any other event. Nothing here is specific to https or
 * websocket - a plugin's own shim supplies `work` and reads the result back
 * through the BUF shape it already has (cap_wasm.h's CAP_WASM_HOST_BUF), the
 * same way cap_wasm_text does for a document.
 *
 * The other half of PLG-38's ask: what happens to the task and whatever it
 * opened if the module traps while the call is still in flight. A job is
 * tracked against its app (cap_wasm_track()) the moment it starts, so
 * cap_wasm's own fault()/cap_wasm_close() release it exactly the way they
 * release anything else the module can no longer be trusted to close itself
 * - see release_cb() in the .c file for how that is made safe against the
 * task still running when it happens.
 */
#include <stdbool.h>
#include <stdint.h>

#include "cap_wasm.h"

typedef struct cap_wasm_async cap_wasm_async_t;

/* Runs on its own task. Blocks for as long as the real call needs to, then
 * calls cap_wasm_async_done() exactly once - from that task, never from the
 * one polling it. Must not touch `resource` (whatever was handed to
 * cap_wasm_async_start(), if anything) after the call into
 * cap_wasm_async_done() returns: the release path may free it out from under
 * an abandoned job the instant that call is made. */
typedef void (*cap_wasm_async_work_fn)(cap_wasm_async_t *job, void *ctx);

/* Start `work` on a new task and track the job against `app`, so a trap or an
 * ordinary close releases `resource` (via `release`) even if `work` never
 * gets to finish. `resource`/`release` may both be NULL for a call that opens
 * nothing worth tracking on its own - the job itself is still tracked, so a
 * trap mid-call cannot land in cap_wasm_async_done() on a struct that was
 * freed out from under it.
 *
 * NULL if `app` already holds CAP_WASM_MAX_RESOURCES resources or the task
 * could not be created - in which case the caller still owns `resource` and
 * must release it itself. */
cap_wasm_async_t *cap_wasm_async_start(cap_wasm_app_t *app,
                                       cap_wasm_async_work_fn work, void *ctx,
                                       void *resource, cap_wasm_release_fn release,
                                       uint32_t stack_bytes);

/* Called from `work`, exactly once, when the blocking call is finished. Up to
 * CAP_WASM_ASYNC_RESULT_MAX - 1 bytes of `result` are copied for a later
 * cap_wasm_async_result() to hand back. Harmless, and does nothing, if the
 * job has since been abandoned (see release_cb() in the .c file). */
#define CAP_WASM_ASYNC_RESULT_MAX 256
void cap_wasm_async_done(cap_wasm_async_t *job, bool ok, const char *result);

/* 0 pending, 1 done and ok, -1 done and failed (or the job pointer is NULL -
 * a module that lost its own handle has nothing left to ask). Called from a
 * host import's attachment: cap_wasm's own worker thread, never `work`'s
 * task. */
int32_t cap_wasm_async_poll(const cap_wasm_async_t *job);

/* Copy the finished result into buf, truncated to fit like cap_wasm_text.
 * Meaningful only once cap_wasm_async_poll() has returned 1. */
int32_t cap_wasm_async_result(const cap_wasm_async_t *job, char *buf, uint32_t cap);

/* The module is done with this job - untrack it from `app` and release its
 * resource, if any, right now. Safe to call whether or not `work` has
 * finished yet: it is exactly the release path a trap uses, just reached by
 * the module's own close verb instead of by a fault. */
void cap_wasm_async_close(cap_wasm_app_t *app, cap_wasm_async_t *job);
