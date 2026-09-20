/* @req PLG-62
 * @req PLG-64
 * @req PLG-20
 *
 * A launch: the slot rides in as the export's own argument, and a TV that
 * has no such app is a refusal the screen says out loud rather than a tap
 * that appears to have worked. Its own file/process, per
 * test_samsung_tv_wasm.c's header.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

/* What tv_launch was actually handed. Recorded through fake_wasm_compute
 * rather than read back afterwards with fake_wasm_last_a(): settled() calls
 * tv_chan(0, 0) after the export returns, so by the time the tick is over
 * "the last call's first argument" is that zero and not the slot. */
static int32_t s_slot_seen = -1;

static int32_t launch_saw(int32_t a, int32_t b)
{
    (void) b;
    s_slot_seen = a;
    /* chan.c's tv_launch answers -1 after reading `"status":404` out of the
     * body, and has already named the app through tv_note. */
    return -1;
}

int main(void)
{
    boot_ready();
    /* The catalogue length the module reports, which is what bounds the slot
     * a verb may name. Read by ensure() on the tick below - which is AFTER
     * the verb, and deliberately so: cap_control_register() happens in
     * init(), so a verb can reach this plugin before its first tick has
     * opened a module to ask. A bounds check that refused on the length it
     * did not have yet rejected every slot, with "must be 0..-1" for a
     * reason; this ordering is what caught that. */
    fake_wasm_answer("tv_apps_count", 9);
    fake_wasm_compute("tv_launch", launch_saw);

    hp_check(fake_control_feed("TVW LAUNCH 3"),
             "TVW LAUNCH takes a slot inside the catalogue");
    hp_tick();
    hp_check(s_slot_seen == 3,
             "the slot rides in as the export's own argument (got %d)",
             (int) s_slot_seen);
    doc_has("App not launched",
            "a 404 body is the TV saying it has no such app, which is a "
            "refusal and not a silent success");
    return hp_done(PLUGIN);
}
