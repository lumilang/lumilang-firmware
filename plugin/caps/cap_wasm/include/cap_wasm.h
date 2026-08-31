#pragma once
/*
 * Capability `wasm` — run a module the device did not compile.
 *
 * Four functions, and the shape of them is the point. An app is opened and
 * closed rather than resident: its linear memory exists between cap_wasm_open()
 * and cap_wasm_close() and nowhere else, so the RAM cost of plugins is one open
 * app rather than N modules. On a part with a few hundred kilobytes of heap
 * that is the difference between a design and a wish, so cap_wasm_close() is
 * measured rather than trusted — see plugin/test/test_qemu.py.
 *
 * Everything a module can reach is an import the host granted it. There is
 * deliberately no way here to hand a module a raw pointer, a file descriptor
 * or the runtime's own handle: the import list is the interface, the permission
 * model and a number a test can count, and all three stop being true the moment
 * this header grows a way around it.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct cap_wasm_app cap_wasm_app_t;

/* Bring the runtime up. Idempotent. */
esp_err_t cap_wasm_up(void);

/* Instantiate `module` (a .wasm image) with its own stack and linear memory.
 * NULL if it does not load, does not instantiate, or does not fit. */
cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes);

/* Call an exported function taking two i32 and returning one. `ok` is set
 * false if the export is missing or the call traps. */
int32_t cap_wasm_call_i32(cap_wasm_app_t *app, const char *fn,
                          int32_t a, int32_t b, bool *ok);

/* Tear the instance down and give its memory back. */
void cap_wasm_close(cap_wasm_app_t *app);
