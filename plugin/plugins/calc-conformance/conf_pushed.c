/* The same twenty checks again, this time through wasm_host_module() with a
 * caller-supplied heap buffer rather than the embedded blob wasm_host.c falls
 * back to - the "no caller and no test" gap PLG-12's own PR named for that
 * function. The buffer is filled from the identical embedded bytes
 * calc_suite_host() just exercised, so a pass here is the claim that the
 * byte-provider seam is transparent: the same module, reached by the seam a
 * pushed module will use later, answers the same twenty questions the same
 * way.
 *
 * wasm_host_module() only records the swap and returns; ensure() honours it
 * at the plugin's next view(), on the task that renders, exactly as
 * wasm_host.h documents. That first view() is inside hp_boot() below, so the
 * embedded default never opens for this run - every check that follows
 * drives the pushed bytes.
 */
/* @req PLG-12 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "hostplug.h"

/* wasm_host_module() itself, forward-declared rather than reached through
 * wasm-host's own include/wasm_host.h - the same convention this file's
 * neighbour (conformance.c) already uses for calc_suite_native/_wasm/_host:
 * a function from another component's translation unit, named here rather
 * than pulled in through a header that belongs to that plugin. plugin.json's
 * `uses` cannot grant it either way (test_boundaries.py refuses an
 * exception for a header another plugin owns), so this is the sanctioned
 * shape, not a workaround. */
esp_err_t wasm_host_module(const uint8_t *bytes, size_t len);

/* The module wasm_host.c falls back to, from the same linker symbol - not a
 * new access point, the same EMBED_FILES blob that file already reads. */
extern const uint8_t mod_wasm_start[] asm("_binary_module_wasm_start");
extern const uint8_t mod_wasm_end[]   asm("_binary_module_wasm_end");

#define CALC_ID "wasm-host"
#define main    calc_suite_pushed_body
#include "../calculator/test_calculator.c"
#undef main

int calc_suite_pushed(void)
{
    /* This suite's own @@CONF line must count its twenty checks, not the
     * embedded arm's forty - the reset lives here, not in the shared
     * dispatcher, because running a second suite for the same plugin is a
     * fact about this suite, not about dispatch. */
    hp_tally_reset();
    size_t len = (size_t) (mod_wasm_end - mod_wasm_start);
    uint8_t *buf = malloc(len);
    if (!buf) {
        return -1;
    }
    memcpy(buf, mod_wasm_start, len);
    if (wasm_host_module(buf, len) != ESP_OK) {
        free(buf);
        return -1;
    }
    /* buf is deliberately not freed: cap_wasm does not copy it in
     * (wasm_binary_freeable), but the host re-opens the same pointer after
     * every stop(), so it has to outlive the override - and this run never
     * hands the embedded module back. A one-time leak the size of the
     * module, in a test-only conformance plugin (plugin.json's
     * runtime_bounds says so), traded against a use-after-free the moment
     * something reopens it. */
    return calc_suite_pushed_body();
}
