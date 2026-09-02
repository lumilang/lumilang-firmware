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
 * plug_api_t has shapes. init() returns a code, view() returns a document,
 * event() takes a verb, and stop() and tick() take and return nothing; that is
 * four, plus the two-integer call the phase-one module still uses. A module
 * exports five functions by agreed name — plug_init, plug_view, plug_event,
 * plug_stop, plug_tick — and PLUG_API_ENTRY_POINTS stays 5.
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
 * Two shapes, because that is what the outward half of plug.h needs — one
 * that takes a string and one that takes nothing. A host function is plain C
 * and never sees an execution environment or a module handle; the runtime
 * bounds-checks the string against the module's memory before this is reached
 * and passes it as an ordinary pointer, so a module cannot use an import to
 * hand the host an address outside itself.
 */
typedef void (*cap_wasm_host_v_fn)(void);
typedef void (*cap_wasm_host_s_fn)(const char *s);

typedef enum {
    CAP_WASM_HOST_V,   /* void f(void)             */
    CAP_WASM_HOST_S,   /* void f(const char *text) */
} cap_wasm_host_kind_t;

/* The table published here is not quite the whole import surface: the runtime
 * adds `cap_wasm_text` so that a verb has a way in. A test counting a
 * module's imports should expect that one on top of what the manifest
 * declares. */

typedef struct {
    const char          *name;   /* the name a module imports it by */
    cap_wasm_host_kind_t kind;
    void                *fn;     /* cap_wasm_host_v_fn or cap_wasm_host_s_fn */
} cap_wasm_host_t;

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
 * buffer the module supplies rather than one the host allocates. */
cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes);

/* Tear the instance down and give its memory back. */
void cap_wasm_close(cap_wasm_app_t *app);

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
