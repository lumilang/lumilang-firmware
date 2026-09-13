#pragma once
/*
 * `ssdp`, as a WASM-hosted plugin can reach it - the second capability in
 * this tree with a verb that waits.
 *
 * cap_time_wasm.h is the shape this follows and PLG-62 carries the argument
 * for it: the translation lives beside the header it translates, so a shim
 * spends one line on it. cap_ws_wasm.h is the template for the part that is
 * local to this file - the search itself cannot answer at once, because a
 * multicast M-SEARCH collects replies for the whole of `timeout_ms`.
 *
 *   - `cap_ssdp_search` carries CAP_WASM_BLOCKS, for the same reason
 *     cap_ws_open does: the build asyncifies the module for this one name and
 *     refuses it if the rewrite did not take (PLG-64/PLG-65). `cap_ssdp_select`
 *     and `cap_ssdp_location` do not - both only read what the search already
 *     collected, so neither has anything to wait for.
 *
 *   - The waiting is cap_ws_wasm's own protocol, not a new one: the search
 *     runs on cap_wasm_async's own task, this hands the blocking half to it
 *     and calls cap_wasm_suspend() to unwind the module, and the count comes
 *     back on the way in during the rewind. There is nothing to hold open
 *     between calls the way a websocket connection is - a search opens and
 *     closes its own socket inside cap_ssdp_search(), entirely on the async
 *     task - so this file tracks no resource beyond the job itself, which
 *     cap_wasm_async_start() already tracks against the app.
 *
 *   - Three verbs where cap_ssdp.h has one, because a module cannot receive a
 *     callback: `search` collects into storage this file owns, `select`
 *     moves a cursor over it, and `location` reads the string at the cursor -
 *     cap_wasm_text's own idiom of a read-out following the verb that filled
 *     it, same as cap_ws_wasm_msg follows cap_ws_recv. Only `location` is
 *     exposed; the module does not need `usn` (native's own on_hit() ignores
 *     it too) and every entry here costs one of cap_wasm.h's sixteen import
 *     slots.
 *
 *   - Filtering a LOCATION down to a bare host, deduping, and stopping at
 *     the first few distinct answers is native samsung_tv.c's on_hit(), not
 *     this capability's - it is plain string scanning a module can do for
 *     itself (strstr/strcspn, no JSON, no libc beyond what wasi-sdk already
 *     gives a module), so this file hands back whatever cap_ssdp_search()
 *     saw, raw, up to CAP_SSDP_WASM_HITS of it.
 *
 * One search in flight, which is what cap_wasm's single worker already
 * allows. The state below is `static` in a header on purpose - it is
 * per-image, the same way the published import table is.
 */
/* @req PLG-62 */
/* @req PLG-64 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_ssdp.h"
#include "cap_wasm.h"
#include "cap_wasm_async.h"

/* A LOCATION header - "http://host:port/path.xml" - is well under this in
 * ordinary use; cap_ssdp.c's own parse buffer is 192, and this is a smaller,
 * separate bound because a module has no use for anything past a URL.
 * Longer ones are truncated, the same as every other BUF verb in this
 * tree. */
#define CAP_SSDP_WASM_LOC_MAX 96

/* Generous headroom over native find_tv()'s own hosts_t (6) - cheap, since a
 * slot is CAP_SSDP_WASM_LOC_MAX bytes and this file keeps exactly one search's
 * worth of them. */
#define CAP_SSDP_WASM_HITS 8

/* The search target string, e.g. "ssdp:all" or a urn:schemas-upnp-org:...
 * line - longer than native ever sends today, but this is the field a caller
 * spells, not one this file invents a bound for. */
#define CAP_SSDP_WASM_ST_MAX 64

/* The blocking half runs on its own task; all it does is one UDP socket's
 * worth of sends and a receive loop (cap_ssdp.c's own stack, plus this file's
 * frames). No TLS depth to allow for, unlike cap_ws's CAP_WS_WASM_STACK. */
#define CAP_SSDP_WASM_STACK 4096

/* Returned when a module was not built to suspend - the same distinct
 * sentinel cap_ws_wasm.h defines for its own verbs, and for the same reason:
 * PLG-65 makes it unreachable from a build in this tree, so a caller that
 * ever sees it has hit something other than "no devices found". */
#define CAP_SSDP_WASM_NOT_SUSPENDED (-100)

/* What the search job reads, and what it fills in. */
static struct {
    char st[CAP_SSDP_WASM_ST_MAX];
    int  timeout_ms;
} cap_ssdp_wasm_s_search;

typedef struct {
    char location[CAP_SSDP_WASM_LOC_MAX];
} cap_ssdp_wasm_hit_t;

static cap_ssdp_wasm_hit_t cap_ssdp_wasm_s_hit[CAP_SSDP_WASM_HITS];
static int      cap_ssdp_wasm_s_n;     /* hits collected by the last search */
static int      cap_ssdp_wasm_s_sel = -1;  /* cap_ssdp_wasm_select()'s cursor */
static int32_t  cap_ssdp_wasm_s_answer;

static cap_wasm_async_t *cap_ssdp_wasm_s_job;
static cap_wasm_app_t   *cap_ssdp_wasm_s_app;
static uint32_t          cap_ssdp_wasm_s_unwind;
static bool              cap_ssdp_wasm_s_suspended;
static bool              cap_ssdp_wasm_s_resuming;

/* Bumped whenever a job is abandoned, so a `work` still running after a trap
 * or a stop() writes its final answer into nothing this file is still
 * showing - cap_ws_wasm.h's own cap_ws_wasm_s_gen carries the full argument
 * for why. What the generation check does NOT close: cap_ssdp_wasm_hit()
 * itself is called many times over the whole of a search's timeout_ms, not
 * once at the end the way cap_ws_wasm_recv_work writes its message, so an
 * abandoned job's still-running cap_ssdp_search() can go on appending into
 * cap_ssdp_wasm_s_hit/s_n for the rest of its own timeout even after a brand
 * new search has reset and started filling the same storage - two tasks
 * writing the same unlocked array at once, wider than the "a few
 * instructions" window cap_ws_wasm_recv_work's own comment names. Closing it
 * needs cap_wasm_async to be able to JOIN a job, the same fix that comment
 * already points at; not a per-capability workaround. */
static uint32_t          cap_ssdp_wasm_s_gen;

/* ------------------------------------------------------- argument parsing */

/* "st|timeout_ms" split on '|', the same as every multi-field verb in this
 * tree - see cap_ws_wasm_field's own comment for why '|' and why the last
 * field takes the remainder unsplit. */
static inline const char *cap_ssdp_wasm_field(const char *s, char *out, size_t n)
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

static inline int cap_ssdp_wasm_int(const char *s)
{
    return atoi(s);
}

/* --------------------------------------------------------------- the job */

/* Called once per responder, on the async task. Appends raw into this file's
 * own storage and stops the search once it is full - the same early-stop
 * discipline native's on_hit() applies at 6, just without the host-filtering
 * and dedup that stays the module's job. */
static inline bool cap_ssdp_wasm_hit(const char *location, const char *usn,
                                     void *user)
{
    (void) usn;
    (void) user;
    if (cap_ssdp_wasm_s_n >= CAP_SSDP_WASM_HITS) {
        return false;
    }
    snprintf(cap_ssdp_wasm_s_hit[cap_ssdp_wasm_s_n].location,
             sizeof cap_ssdp_wasm_s_hit[0].location, "%s",
             location ? location : "");
    cap_ssdp_wasm_s_n++;
    return cap_ssdp_wasm_s_n < CAP_SSDP_WASM_HITS;
}

/* The blocking half: runs on cap_wasm_async's task, entirely off cap_wasm's
 * one worker. `gen` is read out of `ctx` rather than a global, the same way
 * cap_ws_wasm_open_work reads it, so a job started before an abandon can
 * tell it happened and write nothing. */
static inline void cap_ssdp_wasm_search_work(cap_wasm_async_t *job, void *ctx)
{
    uint32_t gen = (uint32_t) (uintptr_t) ctx;
    esp_err_t err = cap_ssdp_search(cap_ssdp_wasm_s_search.st,
                                    cap_ssdp_wasm_s_search.timeout_ms,
                                    cap_ssdp_wasm_hit, NULL);
    if (gen != cap_ssdp_wasm_s_gen) {
        cap_wasm_async_done(job, false, NULL);
        return;
    }
    if (err == ESP_OK) {
        cap_ssdp_wasm_s_answer = cap_ssdp_wasm_s_n;
    } else {
        /* esp_err_t is not uniformly positive - ESP_FAIL is -1 - so a plain
         * negation (cap_ws_wasm_open_work's own trick) would turn ESP_FAIL
         * into +1 here, indistinguishable from one real hit. Forcing the
         * sign instead keeps every failure strictly negative and every hit
         * count (0..CAP_SSDP_WASM_HITS) non-negative, which is what a caller
         * needs to tell the two apart. */
        int32_t code = (int32_t) err;
        cap_ssdp_wasm_s_answer = code < 0 ? code : -code;
    }
    cap_wasm_async_done(job, true, NULL);
}

/* Hand the search to its own task and unwind the module out of this call. */
static inline int32_t cap_ssdp_wasm_wait(void)
{
    cap_ssdp_wasm_s_app = cap_wasm_current_app();
    cap_ssdp_wasm_s_job = cap_wasm_async_start(
        cap_ssdp_wasm_s_app, cap_ssdp_wasm_search_work,
        (void *) (uintptr_t) cap_ssdp_wasm_s_gen, NULL, NULL,
        CAP_SSDP_WASM_STACK);
    if (!cap_ssdp_wasm_s_job) {
        return -(int32_t) ESP_ERR_NO_MEM;
    }
    if (!cap_wasm_suspend(cap_ssdp_wasm_s_unwind)) {
        /* A module built without --asyncify, which PLG-65 refuses at build
         * time. The job is running and tracked and nothing will ever poll
         * it, so it is abandoned here rather than left to write a stale
         * answer into this file after the caller has moved on. */
        cap_ssdp_wasm_s_gen++;
        cap_wasm_async_close(cap_ssdp_wasm_s_app, cap_ssdp_wasm_s_job);
        cap_ssdp_wasm_s_job = NULL;
        return CAP_SSDP_WASM_NOT_SUSPENDED;
    }
    cap_ssdp_wasm_s_suspended = true;
    return 0;
}

static inline bool cap_ssdp_wasm_resumed_here(void)
{
    if (!cap_ssdp_wasm_s_resuming) {
        return false;
    }
    cap_ssdp_wasm_s_resuming = false;
    cap_wasm_resumed();
    return true;
}

/* ---------------------------------------------------------------- the verbs */

/* "st|timeout_ms". The number of hits collected (0..CAP_SSDP_WASM_HITS), or
 * the negated cap_ssdp_search() esp_err_t on refusal. @req PLG-64 */
static inline int32_t cap_ssdp_wasm_search(const char *args)
{
    if (cap_ssdp_wasm_resumed_here()) {
        return cap_ssdp_wasm_s_answer;
    }
    args = cap_ssdp_wasm_field(args, cap_ssdp_wasm_s_search.st,
                               sizeof cap_ssdp_wasm_s_search.st);
    char buf[16];
    cap_ssdp_wasm_field(args, buf, sizeof buf);
    cap_ssdp_wasm_s_search.timeout_ms = cap_ssdp_wasm_int(buf);
    cap_ssdp_wasm_s_n = 0;
    cap_ssdp_wasm_s_sel = -1;
    return cap_ssdp_wasm_wait();
}

/* Decimal index into the last search's results, parsed the way cap_ws_wasm_int
 * parses every other numeric field a module sends as a string. The length of
 * that hit's location string, or -1 if index is out of [0, n) - not blocking,
 * this only moves a cursor over storage the search already filled. */
static inline int32_t cap_ssdp_wasm_select(const char *args)
{
    int idx = cap_ssdp_wasm_int(args);
    if (idx < 0 || idx >= cap_ssdp_wasm_s_n) {
        cap_ssdp_wasm_s_sel = -1;
        return -1;
    }
    cap_ssdp_wasm_s_sel = idx;
    return (int32_t) strlen(cap_ssdp_wasm_s_hit[idx].location);
}

/* The selected hit's location, truncated to fit the module's own buffer the
 * way cap_ws_wasm_msg truncates a message. Empty, and 0, with no selection -
 * an out-of-range select() already cleared the cursor for exactly this. */
static inline int32_t cap_ssdp_wasm_location(char *buf, uint32_t cap)
{
    const char *loc = cap_ssdp_wasm_s_sel >= 0
                     ? cap_ssdp_wasm_s_hit[cap_ssdp_wasm_s_sel].location : "";
    uint32_t n = (uint32_t) strlen(loc);
    if (n + 1 > cap) {
        n = cap ? cap - 1 : 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        buf[i] = loc[i];
    }
    if (cap) {
        buf[n] = 0;
    }
    return (int32_t) n;
}

/* ------------------------------------------- what the shim has to drive */

/*
 * cap_ws_wasm.h's own four, adapted: nothing here holds a connection open
 * between calls, so there is no socket to drop on trap or on the ordinary
 * close - only the in-flight job, if a trap or a stop() lands mid-search.
 */

static inline void cap_ssdp_wasm_unwind_at(uint32_t data_addr)
{
    cap_ssdp_wasm_s_unwind = data_addr;
}

static inline bool cap_ssdp_wasm_waiting(void)
{
    return cap_ssdp_wasm_s_suspended;
}

static inline bool cap_ssdp_wasm_answered(void)
{
    return cap_ssdp_wasm_s_suspended
        && cap_wasm_async_poll(cap_ssdp_wasm_s_job) != 0;
}

static inline void cap_ssdp_wasm_resume(void)
{
    cap_wasm_async_close(cap_ssdp_wasm_s_app, cap_ssdp_wasm_s_job);
    cap_ssdp_wasm_s_job = NULL;
    cap_ssdp_wasm_s_suspended = false;
    cap_ssdp_wasm_s_resuming = true;
}

static inline void cap_ssdp_wasm_clear_inflight(void)
{
    cap_ssdp_wasm_s_suspended = false;
    cap_ssdp_wasm_s_resuming = false;
    cap_ssdp_wasm_s_unwind = 0;
}

/* The module TRAPPED. cap_wasm's fault() has already released the job
 * through cap_wasm_track()'s registry before the call that trapped returned,
 * so the pointer is dangling - drop it rather than close it a second time. */
static inline void cap_ssdp_wasm_forget(void)
{
    cap_ssdp_wasm_s_gen++;
    cap_ssdp_wasm_s_job = NULL;
    cap_ssdp_wasm_s_app = NULL;
    cap_ssdp_wasm_clear_inflight();
}

/* The module is gone the ordinary way - stop() closed it. */
static inline void cap_ssdp_wasm_reset(cap_wasm_app_t *app)
{
    cap_ssdp_wasm_s_gen++;
    if (cap_ssdp_wasm_s_job) {
        cap_wasm_async_close(app, cap_ssdp_wasm_s_job);
        cap_ssdp_wasm_s_job = NULL;
    }
    cap_ssdp_wasm_clear_inflight();
}

/* The three entries a host adds to its table to grant a module `ssdp`, and
 * the one CAP_WASM_BLOCKS flag that says so. */
#define CAP_SSDP_WASM_HOSTS                                                \
    { "cap_ssdp_search",   CAP_WASM_HOST_SI | CAP_WASM_BLOCKS,             \
      (void *) cap_ssdp_wasm_search },                                     \
    { "cap_ssdp_select",   CAP_WASM_HOST_SI,  (void *) cap_ssdp_wasm_select }, \
    { "cap_ssdp_location", CAP_WASM_HOST_BUF, (void *) cap_ssdp_wasm_location }
