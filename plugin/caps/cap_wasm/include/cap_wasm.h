#pragma once
/*
 * Capability `wasm` — run a module the device did not compile.
 *
 * An app is opened and closed rather than resident: its linear memory exists
 * between cap_wasm_open() and cap_wasm_close() and nowhere else, so the RAM
 * cost of plugins is one open app rather than N modules. On a part with a few
 * hundred kilobytes of heap that is the difference between a design and a
 * wish, so cap_wasm_close() is measured rather than trusted — see
 * plugin/test/test_qemu.py.
 *
 * Everything a module can reach is an import the host granted it. There is
 * deliberately no way here to hand a module a raw pointer, a file descriptor
 * or the runtime's own handle: the import list is the interface, the
 * permission model and a number a test can count, and all three stop being
 * true the moment this header grows a way around it. That guardrail is why
 * the call surface below is a short list of concrete signatures rather than
 * one general "call anything" entry point taking a descriptor — a general one
 * would be smaller to write and would put the module's memory layout in the
 * caller's hands.
 *
 * The signatures are the plugin contract's, and there are exactly as many as
 * plug_api_t has shapes a module can implement. init() returns a code,
 * view() returns a document, event() takes a verb, and stop() and tick()
 * take and return nothing; that is four, plus the two-integer call the
 * phase-one module still uses. A module exports five functions by agreed
 * name — plug_init, plug_view, plug_event, plug_stop, plug_tick.
 * PLUG_API_ENTRY_POINTS is 6, not 5, since @req PLG-50 added `reload` -
 * host-side only, the module host's own C function, no sixth export a
 * module could ever provide (it is the seam that hands a module its bytes
 * in the first place, not a thing a module does to itself).
 *
 * Strings cross as (offset, length) into the module's linear memory. That is
 * the ordinary WebAssembly idiom and it is the only one available, because a
 * module's pointer is an offset into a buffer the host owns rather than an
 * address. The direction matters for who copies: on the way out the host
 * copies the bytes before returning them (see cap_wasm_call_text), and on the
 * way in the host puts them in the module's own heap for the length of the
 * call.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct cap_wasm_app cap_wasm_app_t;

/* Bring the runtime up. Idempotent. */
esp_err_t cap_wasm_up(void);

/* ------------------------------------------------------------------ imports
 *
 * What the host lets modules call. This is the whole of a module's reach, so
 * the table registered here is the import surface PLG-12 makes the ABI: a
 * module built against a name this table does not carry does not degrade, it
 * fails to instantiate, which is the intended loud failure.
 *
 * Five shapes, not two. The first pair is what plug.h's outward half needed to
 * get calculator-wasm working at all — one that takes a string and one that
 * takes nothing, both void-returning. Neither can answer a capability call,
 * because a capability answers with a status, a handle or a result and a
 * void-returning import cannot hand one back — which is the whole of the gap
 * PLG-38 names: a module could declare `requires: [time, tcp, ...]` in its
 * manifest and still reach none of it, for want of a way to return anything.
 * The other three close that:
 *
 *   CAP_WASM_HOST_I    a status or tri-state query with nothing to send -
 *                      cap_time_state()'s shape.
 *   CAP_WASM_HOST_SI   a one-shot verb that reports success, a handle or a
 *                      result code - cap_wol_wake() or cap_tcp_probe()'s
 *                      shape, with more than one parameter carried as one
 *                      string the way plug_refresh's state already is.
 *   CAP_WASM_HOST_BUF  a named, per-verb read-out. This is cap_wasm_text's
 *                      own shape - the module supplies the buffer and WAMR
 *                      bounds-checks it before the trampoline runs, so the
 *                      host still never allocates in the module and never
 *                      holds a pointer into it past the call - generalised
 *                      from the one universal "pending text" verb to
 *                      whatever a plugin's own shim wants to name.
 *
 * A host function is still plain C and never sees an execution environment or
 * a module handle; the runtime bounds-checks every string and buffer against
 * the module's own memory before any of these five is reached, so a module
 * cannot use an import to hand the host an address outside itself. Every one
 * is still a concrete, named entry in the same ≤16-slot table
 * cap_wasm_host() publishes below - this widens what a call can say, not
 * what a module may call. */
typedef void    (*cap_wasm_host_v_fn)(void);
typedef void    (*cap_wasm_host_s_fn)(const char *s);
typedef int32_t (*cap_wasm_host_i_fn)(void);
typedef int32_t (*cap_wasm_host_si_fn)(const char *s);
typedef int32_t (*cap_wasm_host_buf_fn)(char *buf, uint32_t cap);

typedef enum {
    CAP_WASM_HOST_V,     /* void  f(void)                        */
    CAP_WASM_HOST_S,     /* void  f(const char *text)             */
    CAP_WASM_HOST_I,     /* int32 f(void)                          */
    CAP_WASM_HOST_SI,    /* int32 f(const char *text)               */
    CAP_WASM_HOST_BUF,   /* int32 f(char *buf, uint32_t cap) -> len  */
} cap_wasm_host_kind_t;

/* The table published here is not quite the whole import surface: the runtime
 * adds `cap_wasm_text` so that a verb has a way in. A test counting a
 * module's imports should expect that one on top of what the manifest
 * declares. */

typedef struct {
    const char          *name;   /* the name a module imports it by */
    cap_wasm_host_kind_t kind;
    void                *fn;     /* the cap_wasm_host_*_fn matching `kind` */
} cap_wasm_host_t;

/* The most entries one table may carry, plus the implicit cap_wasm_text. A
 * table assembled by concatenating a capability's own entries (cap_time_wasm.h
 * and whatever follows it) is where this count is easiest to cross without
 * noticing, so it is a number a shim can _Static_assert against rather than
 * prose plus a runtime refusal.
 *
 * It is also a budget, and a tight one: `time` costs three of the sixteen, and
 * a plugin needing eight capabilities on the same scale does not fit. Raising
 * it is a decision about s_natives[] and not a constant to nudge - see PLG-62
 * and the all-WAMR chain it belongs to. @req PLG-62 */
#define CAP_WASM_MAX_HOSTS 16

/* Publish the import table. Call once, before opening anything; the table
 * must outlive the runtime, so it wants to be static. Registering twice
 * replaces the first table rather than adding to it, because two tables would
 * make "what can a module reach" a question with two answers. */
esp_err_t cap_wasm_host(const cap_wasm_host_t *tab, size_t n);

/* ------------------------------------------------------------------ opening */

/* Instantiate `module` (a .wasm image) with its own stack and linear memory.
 * NULL if it does not load, does not instantiate, or does not fit.
 * `heap_bytes` may be 0, and for the plugin contract it should be: a module
 * needs no heap of its own, because a string travelling inwards lands in a
 * buffer the module supplies rather than one the host allocates.
 *
 * Where the bytes live is not this function's business - flash, or a buffer
 * somebody filled - but *what* they are is: anything not starting with the
 * eight-byte WebAssembly header is refused here, by name, before the runtime
 * is asked. And a module whose stack bounds cannot be established is refused
 * too, at open rather than at its first call. Both refusals matter more the
 * less the caller knows about where the bytes came from. */
cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes);

/* Tear the instance down and give its memory back. */
void cap_wasm_close(cap_wasm_app_t *app);

/* Blocks until whatever cap_wasm call is on the worker thread right now (if
 * any) has returned, then returns itself. A no-op if the worker has never
 * started (cap_wasm_up() never ran, so nothing could be reading anyone's
 * buffer yet).
 *
 * For a caller handing `module` to cap_wasm_open() from one task while a
 * second task is about to free that same buffer once it believes cap_wasm
 * is done with it (@req PLG-50 - plug_api_t.reload()'s deferred-swap
 * callers), "done with it" means this call has returned since the open
 * that used it, not merely that the open call *started*. */
void cap_wasm_quiesce(void);

/* ------------------------------------------------------------------- calling
 *
 * Every one of these refuses on an app that has already trapped, and none of
 * them lets a trap escape: a module that faults ends the call, is marked, and
 * leaves the caller to decide what to show. That is what PLG-16 means by
 * contained on this path, and it is the difference between a plugin that
 * failed and a panel that failed.
 */

/* Call an exported function taking two i32 and returning one. `ok` is set
 * false if the export is missing or the call traps. */
int32_t cap_wasm_call_i32(cap_wasm_app_t *app, const char *fn,
                          int32_t a, int32_t b, bool *ok);

/* Call `void fn(void)`. False if the export is missing or it trapped. */
bool cap_wasm_call_void(cap_wasm_app_t *app, const char *fn);

/* Call `i32 fn(void)`. `ok` distinguishes a real zero from a failure. */
int32_t cap_wasm_call_int(cap_wasm_app_t *app, const char *fn, bool *ok);

/* Call `i64 fn(void)` returning a packed (offset << 32 | length) into the
 * module's linear memory, and copy those bytes out.
 *
 * The returned string belongs to `app` and the caller must not free it. It
 * stays valid until the next call into this app or until cap_wasm_close(),
 * whichever comes first — which is deliberately weaker than a pointer into
 * the module's memory would appear to be, and is the honest bound. WAMR may
 * move a linear memory when it grows, so a native pointer into it survives
 * exactly until the next thing that allocates; handing one out would be a
 * use-after-free with a long fuse. The copy is bounded by
 * CAP_WASM_TEXT_MAX and a module asking for more gets NULL rather than a
 * truncated document, because half a LumiLang document is not a smaller screen,
 * it is a parse error. */
#define CAP_WASM_TEXT_MAX 16384
const char *cap_wasm_call_text(cap_wasm_app_t *app, const char *fn);

/* Call `void fn(void)` with `text` made available to the module for the length
 * of that call. The module reads it by importing
 * `int cap_wasm_text(char *buf, int cap)` - which every module can call
 * whether it declared it or not - and copying into a buffer of its own.
 *
 * Inwards works the opposite way round from outwards, and deliberately. A
 * document comes out as a copy because the host cannot trust a pointer into a
 * memory the runtime may move. A verb goes in without a copy on the host side
 * at all, because the module names the destination and WAMR bounds-checks it.
 * Neither direction leaves either side holding the other's address. False if
 * the export is missing or it trapped. */
bool cap_wasm_call_with_text(cap_wasm_app_t *app, const char *fn,
                             const char *text);

/* Whether this app has trapped. Once true it stays true and every call above
 * refuses, because a module that faulted mid-way through changing its own
 * state is a module whose next answer means nothing. */
bool cap_wasm_faulted(const cap_wasm_app_t *app);

/* ---------------------------------------------------------------- resources
 *
 * A module cannot write its own stop(): a linked plugin frees what it holds
 * by hand (samsung_tv.c's stop() calls cap_ws_close() itself), and a module
 * that has just trapped cannot be asked to do the equivalent, because it is
 * exactly the thing PLG-16 says may not be trusted to run another
 * instruction. So the host runs it instead - the same "one place decides"
 * discipline fault() already uses for whether an app is finished at all,
 * extended from a screen to whatever native resource a capability opened on
 * the module's behalf: a socket a bridge (cap_wasm_async.h) is polling, a
 * websocket a shim tracked directly. cap_wasm_track() records it against the
 * app that caused it to open; release() runs exactly once, the moment the
 * app is done - by cap_wasm_close() when a module closes cleanly, by
 * fault() the instant a trap says it cannot be trusted to.
 *
 * Two slots, not a general table: one persistent connection (a websocket)
 * and one in-flight one-shot call (an https request) is the most any of
 * PLG-38's four target plugins holds open at once, and cap_wasm's own worker
 * is single-threaded by construction, so a third can never arrive while
 * those two are still open. */
#define CAP_WASM_MAX_RESOURCES 2

typedef void (*cap_wasm_release_fn)(void *resource);

/* Register `resource`, to be released by `release` when this app closes or
 * faults - whichever comes first. ESP_ERR_NO_MEM if the app already holds
 * CAP_WASM_MAX_RESOURCES; ESP_ERR_INVALID_ARG for a NULL app or release. */
esp_err_t cap_wasm_track(cap_wasm_app_t *app, void *resource,
                         cap_wasm_release_fn release);

/* Forget a resource its own owner already released normally (matched by
 * pointer against what cap_wasm_track() was given), so the app's teardown
 * does not call release() a second time on it. A no-op if it is not
 * tracked. */
void cap_wasm_untrack(cap_wasm_app_t *app, void *resource);

/* The app whose export is currently executing, for the length of that call -
 * the same "one call in flight" guarantee cap_wasm_call_with_text's pending
 * text already relies on. A host function that opens a resource on the
 * module's behalf calls this to learn which app to track it against, rather
 * than every host function signature growing an app parameter. NULL outside
 * a call. */
cap_wasm_app_t *cap_wasm_current_app(void);
