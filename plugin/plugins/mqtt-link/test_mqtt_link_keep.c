/* @req DEV-16
 *
 *
 * A broker provisioned into `keep` wins over the build's defines
 * (HOST_ONLY_DEFS' host-test URI here). test_mqtt_link_halfkept.c: the refusal.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "esp_log.h"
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
    fake_ident_provision();
    fake_keep_seed("mqtt-link", "uri", "mqtts://203.0.113.7:31204");
    fake_keep_seed("mqtt-link", "id", "android-1");
    fake_keep_seed("mqtt-link", "cn", "mosquitto.example.internal");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    host_log_level = ESP_LOG_VERBOSE;     /* every level a device could send */
    hp_capture();
    hp_boot();
    wait_tick();
    fake_mqtt_connect();
    hp_advance_ms(61000);
    hp_tick();                            /* a health publish */
    char *said = hp_uncapture();
    host_log_level = ESP_LOG_WARN;
    hp_check(said && strstr(said, "broker from keep, account <Redact>android-1</Redact>"),
             "the capture saw mqtt-link's own log lines");
    hp_check(said && !strstr(said, "s3cret"),
             "and nothing mqtt-link printed carries the secret (BIZ-4)");
    free(said);

    hp_eq_str(fake_mqtt_last_uri(), "mqtts://203.0.113.7:31204",
              "dials the provisioned broker, not the build's");
    hp_eq_str(fake_mqtt_last_username(), "android-1",
              "authenticates as the provisioned id");
    hp_eq_str(fake_mqtt_last_common_name(), "mosquitto.example.internal",
              "and verifies the certificate against the provisioned name");
    hp_eq_str(cap_mqtt_id(), FAKE_IDENT_ID, "cap_mqtt's id is the panel's, not the provisioned account's");

    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/" FAKE_IDENT_ID "/dn/ctrl",
              "the control channel lives under the panel's id");
    int retain = -1;
    const char *announce = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/announce", NULL, &retain);
    hp_check(announce && !strstr(announce, "claim") && retain == 1,
             "with no claim kept, only the retained announce goes up (WEB-16)");

    return hp_done("mqtt-link takes its broker from keep (plugin)");
}
