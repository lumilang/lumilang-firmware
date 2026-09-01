/* @req PLG-21
 * A fake of the `wasm` capability. Exactly cap_wasm's exposes list.
 *
 * It does not interpret WebAssembly. A plugin that ships a module and calls
 * into it is testable here only as far as "it asked for this function with
 * these arguments"; whether the module computes the right answer is a
 * question for the real interpreter, on the emulator.
 */
#include "cap_wasm.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

struct cap_wasm_app { int open; };

#define MAX_FN 8

static struct { char fn[32]; int32_t result; } s_fn[MAX_FN];
static int s_nfn;
static esp_err_t s_up = ESP_OK;
static int s_calls;
static struct cap_wasm_app s_app;

void fake_wasm_reset(void)
{
    s_nfn = 0;
    s_up = ESP_OK;
    s_calls = 0;
    s_app.open = 0;
}

/* --- the capability's own surface ------------------------------------- */

esp_err_t cap_wasm_up(void) { return s_up; }

cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes)
{
    (void) stack_bytes;
    (void) heap_bytes;
    if (s_up != ESP_OK || !module || len < 8) return NULL;
    /* The four magic bytes, because a plugin handing this capability
     * something that is not a module is a bug the fake can still find. */
    if (memcmp(module, "\0asm", 4) != 0) return NULL;
    s_app.open = 1;
    return &s_app;
}

int32_t cap_wasm_call_i32(cap_wasm_app_t *app, const char *fn,
                          int32_t a, int32_t b, bool *ok)
{
    (void) a;
    (void) b;
    s_calls++;
    if (!app || !app->open || !fn) {
        if (ok) *ok = false;
        return 0;
    }
    for (int i = 0; i < s_nfn; i++) {
        if (!strcmp(s_fn[i].fn, fn)) {
            if (ok) *ok = true;
            return s_fn[i].result;
        }
    }
    if (ok) *ok = false;
    return 0;
}

void cap_wasm_close(cap_wasm_app_t *app)
{
    if (app) app->open = 0;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_wasm_set_up(esp_err_t err) { s_up = err; }

void fake_wasm_answer(const char *fn, int32_t result)
{
    if (s_nfn >= MAX_FN) return;
    snprintf(s_fn[s_nfn].fn, sizeof(s_fn[0].fn), "%s", fn ? fn : "");
    s_fn[s_nfn].result = result;
    s_nfn++;
}

int fake_wasm_call_count(void) { return s_calls; }
