/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 * @req PLG-72
 *
 * A key job that settles not delivered. See test_samsung_tv_wasm.c's header
 * for why this is its own file/process.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

int main(void)
{
    boot_ready();
    fake_wasm_answer("tv_key", -1);

    fake_control_feed("TVW KEY POWER");
    hp_tick();
    doc_has("Key not sent", "tv_key's non-zero is the not-delivered case");
    doc_lacks("Delivered to the TV.", "a failed key is never worded as sent");
    return hp_done(PLUGIN);
}
