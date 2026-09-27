/* @req DEV-16
 *
 * A broker provisioned into `keep` wins over the build's defines
 * (HOST_ONLY_DEFS' host-test URI here). test_mqtt_link_halfkept.c: the refusal.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"

static void wait_tick(void)
{
    hp_advance_ms(1000);
    hp_tick();
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtts://203.0.113.7:31204");
    fake_keep_seed("mqtt-link", "id", "android-1");
    fake_keep_seed("mqtt-link", "cn", "mosquitto.example.internal");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    hp_boot();
    wait_tick();

    hp_eq_str(fake_mqtt_last_uri(), "mqtts://203.0.113.7:31204",
              "dials the provisioned broker, not the build's");
    hp_eq_str(fake_mqtt_last_username(), "android-1",
              "authenticates as the provisioned id");
    hp_eq_str(fake_mqtt_last_common_name(), "mosquitto.example.internal",
              "and verifies the certificate against the provisioned name");
    hp_eq_str(cap_mqtt_id(), "android-1", "cap_mqtt's id is the provisioned one");

    fake_mqtt_connect();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/android-1/dn/ctrl",
              "the control channel lives under the provisioned id");

    return hp_done("mqtt-link takes its broker from keep (plugin)");
}
