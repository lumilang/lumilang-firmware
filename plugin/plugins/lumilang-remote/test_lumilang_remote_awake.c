/* @req PWR-2
 * A panel that never sleeps does not subscribe dn/lumilang/rev.
 */
#include "test_lumilang_remote_wake.h"

int main(void)
{
    s_kind = CAP_CONTROL_SLEEP_NONE;
    start();
    hp_check(fake_mqtt_subscribe_qos(REV_LEAF) < 0, "a mains panel leaves dn/lumilang/rev alone");
    hp_check(screen_subscribed(), "and subscribes its screen as ever");
    return hp_done("lumilang-remote wake, mains (plugin)");
}
