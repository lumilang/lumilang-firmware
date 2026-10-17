/* @req PWR-2
 * A timer wake whose retained `rev` carries the hashes the record holds fetches nothing and tells the core.
 *
 *     python3 plugin/host/harness.py test lumilang-remote
 */
#include "test_lumilang_remote_wake.h"

int main(void)
{
    s_known = true;
    start();
    hp_check(fake_mqtt_subscribe_qos(REV_LEAF) >= 0, "a woken sleeper subscribes dn/lumilang/rev");
    hp_check(!screen_subscribed(), "and, with hashes to compare, neither the document nor the state");
    fake_mqtt_deliver_retained(REV_LEAF, REV(7, PAGE_HASH, STATE_HASH));
    wake(500);
    hp_eq_int(s_skips, 1, "equal hashes tell the core the glass is current");
    hp_check(!screen_subscribed(), "and nothing is subscribed afterwards");
    wake(5000);
    hp_check(!screen_subscribed() && s_skips == 1, "a late wait does not turn the skip into a fetch");
    return hp_done("lumilang-remote wake, same revision (plugin)");
}
