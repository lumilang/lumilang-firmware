/* @req PLG-151
 * @req PWR-2
 * A woken sleeper whose named source differs from what its record was drawn from fetches the screen, although `rev`
 * carries the same document and state.
 *
 *     python3 plugin/host/harness.py test lumilang-remote
 */
#include "test_lumilang_remote_wake.h"

#define SOURCE_LEAF "disp/" FAKE_IDENT_ID "/dn/lumilang/state/cluster"

int main(void)
{
    s_known = true;
    start();
    int source = fake_mqtt_subscribe_rank("disp/" FAKE_IDENT_ID "/dn/lumilang/state/+");
    hp_check(source >= 0 && source < fake_mqtt_subscribe_rank(REV_LEAF), "sources are subscribed before dn/lumilang/rev");
    fake_mqtt_deliver_retained(SOURCE_LEAF, "{\"load\":1}");
    fake_mqtt_deliver_retained(REV_LEAF, REV(7, PAGE_HASH, STATE_HASH));
    wake(500);
    hp_eq_int(s_skips, 0, "the record was drawn without this source: no skip");
    hp_check(screen_subscribed(), "the screen is fetched");
    hp_open("lumilang-remote");
    fake_mqtt_deliver_retained(STATE_LEAF, STATE);
    fake_mqtt_deliver_retained(DOC_LEAF, PAGE);
    wake(1000);
    hp_check(s_notes > 0 && s_noted_state != 0xe5255042cc4693f9ULL, "the record then carries the source with the state");
    uint64_t with_source = s_noted_state;
    fake_mqtt_deliver(SOURCE_LEAF, "{\"load\":2}");
    wake(1000);
    hp_check(s_noted_state != with_source, "and a changed source changes it");
    fake_mqtt_deliver(SOURCE_LEAF, "");
    wake(1000);
    hp_check(s_noted_state == 0xe5255042cc4693f9ULL, "with the source gone it is the state's own hash again");
    return hp_done("lumilang-remote wake, a named source (plugin)");
}
