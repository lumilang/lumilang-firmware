/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 * @req PLG-72
 *
 * A trap mid-call is finished()'s other caller (the missing-unwind-buffer
 * path is the first) and both draw the same terminal screen. See
 * test_samsung_tv_wasm.c's header for why this is its own file/process -
 * this one leaves the shim broken for good on purpose, which is exactly why
 * nothing else may share its process.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

int main(void)
{
    boot_ready();
    fake_wasm_trap("tv_channel");

    fake_control_feed("TVW OPEN 10.0.2.2");
    hp_tick();
    doc_has("Channel unavailable", "a trap mid-call is finished()'s other "
            "caller, same screen as the missing-unwind-buffer path");
    doc_has("Reopening or restarting", "and the note says something a "
            "person can act on, not just that it stopped");
    return hp_done(PLUGIN);
}
