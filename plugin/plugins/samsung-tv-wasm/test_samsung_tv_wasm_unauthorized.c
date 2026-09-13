/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 * @req PLG-72
 *
 * A channel job that settles not paired. See test_samsung_tv_wasm.c's header
 * for why this is its own file/process.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 *
 * The specific reason a real TV gave ("the TV refused this panel...") is
 * chan.c's own tv_note line, read back here through h_note()/s_note -
 * module code, and none runs under this fake (test_samsung_tv_wasm.c's
 * header). So the settled note below is s_note's untouched default, empty;
 * what is real and asserted is the state word and that a non-zero result
 * never reads as the positive line a paired one gets.
 */
#include "test_common.h"

int main(void)
{
    boot_ready();
    fake_wasm_answer("tv_channel", 6);      /* chan.c's R_UNAUTHORIZED */

    fake_control_feed("TVW OPEN 10.0.2.2");
    hp_tick();
    doc_has("Not paired", "result 6 is chan.c's R_UNAUTHORIZED");
    doc_lacks("This panel can now send keys to the TV.",
              "a refused pairing is never worded as a success");
    return hp_done(PLUGIN);
}
