/* @req PLG-21
 *
 * The `wasm` capability's double.
 *
 * @mirrors plugin/caps/cap_wasm/cap_wasm.c
 *   cap_wasm_up        idempotent; ESP_ERR_NO_MEM or ESP_FAIL when it will not
 *   cap_wasm_open      brings the runtime up itself; NULL for anything that
 *                      does not load or instantiate
 *   cap_wasm_call_i32  writes *ok = false before anything else, so a caller
 *                      that ignores the return value still sees the failure;
 *                      a NULL app returns 0 with ok false; a trap returns 0
 *                      with ok false
 *   cap_wasm_close     ignores NULL
 *
 * It does not interpret WebAssembly, and the boundary of what a test may
 * conclude is right there. "The plugin asked for this function with these
 * arguments and handled the answer" is testable. "The module computes the
 * right answer" is a question for the real interpreter, on the emulator.
 *
 * The one piece of validation kept is the magic number, because a plugin that
 * hands this capability something that is not a module is a bug the double can
 * still find - the real wasm_runtime_load() would reject it too, and both
 * answer NULL.
 */
#include "cap_wasm.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

struct cap_wasm_app { int open; };

#define MAX_FN 8

static struct { char fn[32]; int32_t result; bool trap; } s_fn[MAX_FN];
static int s_nfn;
static esp_err_t s_up_err = ESP_OK;
static bool s_up;
static int  s_calls;
static struct cap_wasm_app s_app[2];
static int  s_open;

void fake_wasm_reset(void)
{
    s_nfn = 0;
    s_up_err = ESP_OK;
    s_up = false;
    s_calls = 0;
    memset(s_app, 0, sizeof(s_app));
    s_open = 0;
}

esp_err_t cap_wasm_up(void)
{
    if (s_up) {
        return ESP_OK;
    }
    if (s_up_err != ESP_OK) {
        return s_up_err;
    }
    s_up = true;
    return ESP_OK;
}

cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes)
{
    (void) stack_bytes;
    (void) heap_bytes;
    if (cap_wasm_up() != ESP_OK) {
        return NULL;
    }
    if (!module || len < 8 || memcmp(module, "\0asm", 4) != 0) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(s_app) / sizeof(s_app[0]); i++) {
        if (!s_app[i].open) {
            s_app[i].open = 1;
            s_open++;
            return &s_app[i];
        }
    }
    return NULL;
}

int32_t cap_wasm_call_i32(cap_wasm_app_t *app, const char *fn,
                          int32_t a, int32_t b, bool *ok)
{
    (void) a;
    (void) b;
    if (ok) {
        *ok = false;                  /* first, as the real one does */
    }
    if (!app) {
        return 0;
    }
    s_calls++;
    if (!app->open || !fn) {
        return 0;
    }
    for (int i = 0; i < s_nfn; i++) {
        if (!strcmp(s_fn[i].fn, fn)) {
            if (s_fn[i].trap) {
                return 0;             /* trapped: ok stays false */
            }
            if (ok) {
                *ok = true;
            }
            return s_fn[i].result;
        }
    }
    return 0;                          /* the module exports no such function */
}

void cap_wasm_close(cap_wasm_app_t *app)
{
    if (app && app->open) {
        app->open = 0;
        s_open--;
    }
}

/* ------------------------------------------------------- what a test says */

void fake_wasm_set_up(esp_err_t err) { s_up_err = err; }

static void put(const char *fn, int32_t result, bool trap)
{
    if (s_nfn >= MAX_FN) {
        return;
    }
    snprintf(s_fn[s_nfn].fn, sizeof(s_fn[0].fn), "%s", fn ? fn : "");
    s_fn[s_nfn].result = result;
    s_fn[s_nfn].trap = trap;
    s_nfn++;
}

void fake_wasm_answer(const char *fn, int32_t result) { put(fn, result, false); }
void fake_wasm_trap(const char *fn)                   { put(fn, 0, true); }
int  fake_wasm_call_count(void) { return s_calls; }
int  fake_wasm_open_apps(void)  { return s_open; }
