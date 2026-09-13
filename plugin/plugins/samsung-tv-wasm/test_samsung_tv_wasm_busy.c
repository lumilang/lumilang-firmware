/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 * @req PLG-72
 *
 * The one scenario test_samsung_tv_wasm.c cannot also cover: a job that
 * never lets go of the module. Scripting `asyncify_get_state` to 1 stands in
 * for "the module suspended, waiting on the TV" well enough for this
 * boundary - enter() takes the same branch a real unwind takes
 * (tv_unwind_used() is read, s_suspensions counts it, settled() is never
 * reached) - but nothing in fake_cap_wasm.c ever makes cap_ws_wasm_waiting()
 * true afterward, since that is real module code answering a real
 * suspended import, and none runs here. So once this file puts the shim in
 * that state there is no script that lets it settle again: this is its own
 * process (plugin/host/harness.py runs every test_*.c separately) precisely
 * so that permanence costs nothing outside this one file.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

static void a_channel_job_shows_busy_and_does_not_settle_early(void)
{
    boot_ready();
    fake_wasm_answer("tv_channel", 0);            /* never read: see below */
    fake_wasm_answer("asyncify_get_state", 1);   /* see this file's header */

    hp_check(fake_control_feed("TVW OPEN 10.0.2.2"),
              "TVW OPEN is claimed the moment the channel is idle");
    hp_tick();
    doc_has("tvwasm_busy_state", "starting a job draws the busy document, "
            "not the status one");
    doc_has("Connecting to the TV", "and says which job, not a generic "
            "\"working\"");
    doc_lacks("tvwasm_state", "the old status screen is gone while the "
              "channel is in flight, not layered under the new one");

    /* Nothing above ever lets the module finish, so a second tick must find
     * the same job still running - not restarted, not settled early. */
    hp_tick();
    doc_has("Connecting to the TV", "a busy screen a real pairing wait "
            "would hold for up to 30 s does not flicker or reset");
}

int main(void)
{
    a_channel_job_shows_busy_and_does_not_settle_early();
    return hp_done(PLUGIN);
}
