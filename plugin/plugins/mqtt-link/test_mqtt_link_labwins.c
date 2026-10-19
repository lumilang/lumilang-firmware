/* @req PLAB-30
 * @req DEV-16
 *
 * A lab image (MQTT_LINK_BUILD_WINS) dials its build's broker and id even on a
 * board provisioned in keep; test_mqtt_link_keep.c is the image without it.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
/* host-def: -DMQTT_LINK_BUILD_WINS=1 */
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_ident_provision();
    fake_keep_seed("mqtt-link", "uri", "mqtts://203.0.113.7:31204");
    fake_keep_seed("mqtt-link", "id", "android-1");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    hp_boot();
    hp_advance_ms(1000);
    hp_tick();
    fake_mqtt_connect();

    hp_eq_str(fake_mqtt_last_uri(), "mqtt://host-test.invalid:1883",
              "dials the build's broker, not the provisioned one");
    hp_eq_str(fake_mqtt_last_username(), "host-test", "authenticates as the build's id");
    hp_eq_str(cap_mqtt_id(), FAKE_IDENT_ID, "cap_mqtt's id is the panel's, not the build's account");
    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/" FAKE_IDENT_ID "/dn/ctrl",
              "the control channel lives under the panel's id");

    return hp_done("a lab image answers as its lab over keep (plugin)");
}
