/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 * @req PLG-72
 *
 * A key job that settles delivered. See test_samsung_tv_wasm.c's header for
 * why this is its own file/process.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

int main(void)
{
    boot_ready();
    fake_wasm_answer("tv_key", 0);

    hp_check(fake_control_feed("TVW KEY POWER"),
              "TVW KEY is claimed the moment the channel is idle");
    hp_tick();
    doc_has("Key sent", "tv_key's 0 is samsung_tv.c's send_key() contract "
            "for delivered");
    doc_has("Delivered to the TV.", "a settled key gets its own line, not "
            "the channel's");
    return hp_done(PLUGIN);
}
