/* @req PWR-2
 * @req PWR-6
 * A wake that may not skip (a key, a first boot) subscribes the screen at once; a panel that never sleeps has no rev.
 */
#include "test_lumilang_remote_wake.h"

int main(void)
{
    s_known = false;
    start();
    hp_check(screen_subscribed(), "a wake with no hashes to compare subscribes the document and the state");
    hp_check(fake_mqtt_subscribe_rank(STATE_LEAF) >= 0 && fake_mqtt_subscribe_rank(STATE_LEAF) < fake_mqtt_subscribe_rank(DOC_LEAF),
             "the state first, so a replay of retained messages never builds the document without it (PWR-6)");
    hp_check(fake_mqtt_subscribe_qos(REV_LEAF) >= 0, "and still reads rev, for its counter");
    fake_mqtt_deliver_retained(REV_LEAF, REV(9, PAGE_HASH, STATE_HASH));
    wake(500);
    hp_eq_int(s_skips, 0, "a rev that matches nothing the record held does not skip");
    return hp_done("lumilang-remote wake, nothing to compare (plugin)");
}
