/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 * @req PLG-72
 *
 * samsung-tv-wasm's idle screen, at boot and with no module ever opened.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 *
 * One scenario per file, each its own process (plugin/host/harness.py runs
 * every test_*.c in a plugin separately) - this plugin's own state
 * (s_app, s_running, s_broken...) is real product code with no reset
 * entrypoint of its own, exactly as it has none on a device, so nothing
 * later in one process can assume an earlier scenario's job ever settled,
 * opened a module, or left the shim workable. test_samsung_tv_wasm_busy.c's
 * header has the fuller version of this note, for the one scenario it
 * actually bites.
 */
#include "test_common.h"

int main(void)
{
    boot_ready();

    doc_has("tvwasm_state", "the idle screen carries its status widget");
    doc_has("Not connected", "a fresh boot has never opened a channel");
    doc_has("Waiting to be told which TV to connect to.",
            "and says so rather than repeating the old screen's "
            "implementation-facing subtitle");
    return hp_done(PLUGIN);
}
