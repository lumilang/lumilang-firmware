/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 * @req PLG-72
 *
 * A channel job that settles paired. See test_samsung_tv_wasm.c's header for
 * why this is its own file/process rather than one function among several.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 *
 * fake_cap_wasm.c answers a module call synchronously and has no notion of
 * a module suspending mid-call - nothing here runs a real interpreter (that
 * is plugin/test/test_wasm_conformance.py's job, over WAMR, and the
 * emulator's, over a real TV) - so this settles the very first tick rather
 * than after a real pairing wait. test_samsung_tv_wasm_busy.c is where the
 * busy screen's own persistence is checked instead.
 */
#include "test_common.h"

int main(void)
{
    boot_ready();
    fake_wasm_answer("tv_channel", 0);      /* chan.c's R_PAIRED */

    fake_control_feed("TVW OPEN 10.0.2.2");
    hp_tick();
    doc_has("tvwasm_state", "a settled job draws the status document");
    doc_has("Paired", "result 0 is chan.c's R_PAIRED");
    doc_has("This panel can now send keys to the TV.",
            "a clean pairing gets a positive line, not the suspension count "
            "the old screen showed instead");
    doc_lacks("tvwasm_busy", "and the busy screen is gone, not left "
              "underneath");
    return hp_done(PLUGIN);
}
