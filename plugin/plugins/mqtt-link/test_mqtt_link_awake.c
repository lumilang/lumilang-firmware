/* @req PWR-2
 *
 * A core that never sleeps (no hook of its own, so cap_control's weak answers stand) leaves mqtt-link as it was: a clean
 * session, QoS 1 subscriptions, the announce on every connect, no power settings taken, no goodbye wanted.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

int main(void)
{
    provision_plaintext_broker();

    hp_check(hp_boot() == 0, "mqtt-link starts");
    for (int pass = 0; pass < 3; pass++) {
        hp_advance_ms(1000);
        hp_tick();
        hp_settle(100);
    }
    hp_check(cap_control_sleep_kind() == CAP_CONTROL_SLEEP_NONE, "the core says it never sleeps");
    hp_check(!fake_mqtt_keeps_session(), "so the session starts clean");
    fake_mqtt_connect();
    char subscribed[96];
    snprintf(subscribed, sizeof subscribed, "disp/%s/dn/config/power", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(subscribed), 1, "and subscriptions are QoS 1");
    char announce[96];
    snprintf(announce, sizeof announce, "disp/%s/up/announce", cap_mqtt_id());
    hp_check(fake_mqtt_published(announce, NULL, NULL) != NULL, "and the announce goes out");
    hp_check(!cap_control_power_config("{\"sleep\":\"deep\"}", 16), "power settings have nowhere to go");
    return hp_done("mqtt-link on a core that never sleeps (plugin)");
}
