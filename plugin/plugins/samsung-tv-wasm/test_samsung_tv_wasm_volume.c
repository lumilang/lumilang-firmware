/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 *
 * The volume read-back: tv_volume answers the level, so any non-negative is
 * a reading and the screen says what it was. Its own file/process, per
 * test_samsung_tv_wasm.c's header.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

int main(void)
{
    boot_ready();
    fake_wasm_answer("tv_volume", 14);

    hp_check(fake_control_feed("TVW VOLUME"),
             "TVW VOLUME is claimed while the channel is idle");
    hp_tick();
    doc_has("Volume read", "tv_volume's non-negative answer is the level");
    doc_has("The TV is at volume 14.",
            "and the level itself reaches the panel - a remote that read it "
            "back and then did not show it would have asked for nothing");
    return hp_done(PLUGIN);
}
