/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 *
 * The catalogue read `https` adds, at the one boundary a host test can see:
 * the control verb that claims the command slot, the export the shim then
 * enters, and the headline and line its result becomes. What the module does
 * inside that export is the wasm-conformance suite's and QEMU's to check -
 * the fake cap_wasm executes no module, which is why this scripts
 * fake_wasm_answer() rather than a television.
 *
 * One scenario per process, which is this plugin's own convention: see
 * test_samsung_tv_wasm.c's header for why. The volume read and the launch
 * are the two files beside this one.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

int main(void)
{
    boot_ready();
    /* Read by ensure() on the first tick, which is the same tick the job
     * below settles in - so it is registered before that tick, not after. */
    fake_wasm_answer("tv_apps_count", 9);
    /* A mask of 0 is a real answer - a TV with none of the nine installed -
     * and not a refusal; only a negative is "nothing on :8001 answered". */
    fake_wasm_answer("tv_apps", 0);

    hp_check(fake_control_feed("TVW APPS"),
             "TVW APPS is claimed while the channel is idle");
    hp_tick();
    doc_has("Apps read", "a mask of 0 is an answer, so the headline is a "
            "reading and not a failure");
    doc_has("0 of 9 apps are installed on this TV.",
            "the line counts the mask's bits against the catalogue length "
            "the module itself reported, not a nine spelled twice");
    doc_lacks("tvwasm_busy", "and the busy screen is gone, not left "
              "underneath");
    return hp_done(PLUGIN);
}
