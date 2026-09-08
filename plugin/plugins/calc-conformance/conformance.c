/*
 * Both calculators, the same twenty checks, one boot.
 *
 * The host harness cannot answer whether the module behaves like the plugin it
 * replaces, and that is not a gap in the harness. Tier 1 links
 * plugin/host/fakes/fake_cap_wasm.c, which is a model of the capability and
 * not an interpreter: it can say that cap_wasm_open() rejects something that
 * is not a module, and it cannot execute one. So the conformance question has
 * to be asked where a module actually runs, which is the device.
 *
 * What makes that cheap is that plugin/host/core/host_plug.c is portable. It
 * includes hostplug.h, four libc headers, esp_log.h and esp_timer.h, all of
 * which are real here and shimmed on the host rather than the other way round.
 * So the runtime under these checks is the same runtime under the host's: the
 * real plug.c, the real generated set table, the real init/view/event/tick
 * order. Only the clock differs, and only because on a device it advances by
 * itself.
 *
 * Every suite is the same file - plugin/plugins/calculator/test_calculator.c -
 * included once per arm with CALC_ID set differently. No copy knows which kind
 * of plugin it is driving, because the checks reach a plugin only through
 * hostplug.h and never name an entry point. That is what lets "the module is
 * indistinguishable from the plugin it replaces" be a thing a machine decides.
 *
 * The wasm-host image runs the suite twice: once against the module the image
 * carries (calc_suite_host, the ordinary boot path) and once against a heap
 * buffer this test copies the same bytes into and hands to wasm_host_module()
 * (calc_suite_pushed, conf_pushed.c) - the byte-provider seam PLG-12's own PR
 * left with no caller and no test.
 *
 * It runs from init(), before anything is on screen, and re-enters
 * plug_start_all() through hp_boot(); the guard below is what stops that being
 * infinite.
 */
/* @req PLG-12 */
/* @req PLG-20 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "hostplug.h"
#include "plug.h"

int calc_suite_native(void);
int calc_suite_wasm(void);
int calc_suite_host(void);
int calc_suite_pushed(void);

static bool s_ran;

/* Which calculator this image was composed with.
 *
 * One app per image, because the checks open the set's *home* app and a set
 * with two calculators in it has only one home - which is how the first run of
 * this drove the native plugin twice and reported the module as passing
 * nineteen checks it had never been asked. So the two images are built
 * separately, each with one calculator in it, exactly the way the host harness
 * composes a single plugin, and this runs whichever suite matches. */
static bool composed_with(const char *id)
{
    for (size_t i = 0; i < g_plug_count; i++) {
        if (!strcmp(g_plug_set[i].id, id)) {
            return true;
        }
    }
    return false;
}

static esp_err_t init(void)
{
    if (s_ran) {
        return ESP_OK;      /* the nested plug_start_all() inside hp_boot() */
    }
    s_ran = true;

    int rc = -1;
    const char *which = "none";
    hp_tally_reset();
    if (composed_with("calculator-wasm")) {
        which = "calculator-wasm";
        rc = calc_suite_wasm();
    } else if (composed_with("wasm-host")) {
        which = "wasm-host";
        rc = calc_suite_host();
        /* wasm_host_module() has no other caller anywhere in the tree - this
         * is the seam PLG-12's own PR left untested. calc_suite_pushed()
         * resets the tally itself before it runs, so this suite's own
         * @@CONF line counts its own twenty checks, not forty. */
        int rc2 = calc_suite_pushed();
        printf("@@CONF {\"id\":\"wasm-host-pushed\",\"failures\":%d,\"pass\":%s}\n",
               rc2, rc2 == 0 ? "true" : "false");
        /* Combine, don't overwrite: if both arms fail, the final @@CONF line
         * below must still count the embedded arm's own failures rather than
         * silently discarding them in favour of the pushed arm's count. */
        rc += rc2;
    } else if (composed_with("calculator")) {
        which = "calculator";
        rc = calc_suite_native();
    }

    /* One machine-readable line, so the emulator harness asserts on the
     * verdict rather than on the prose above it. */
    printf("@@CONF {\"id\":\"%s\",\"failures\":%d,\"pass\":%s}\n",
           which, rc, rc == 0 ? "true" : "false");
    fflush(stdout);
    return ESP_OK;
}

static const char *view(void) { return NULL; }   /* a library, not a screen */

const plug_api_t calc_conformance_api = {
    .init  = init,
    .view  = view,
    .event = NULL,
    .stop  = NULL,
    .tick  = NULL,
};
