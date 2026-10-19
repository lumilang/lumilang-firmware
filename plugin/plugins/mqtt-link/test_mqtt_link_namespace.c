/* @req DEV-40
 *
 * A panel's session name and every topic it uses are its ident id, from the first byte it sends: the account it logs in
 * as is only an account. Without the id (no key yet) it dials nothing.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_ident.h"
#include "cap_keep.h"
#include "cap_mqtt.h"
#include "esp_log.h"
#include "fakes.h"
#include "hostplug.h"

static void run(int ticks, int ms)
{
    for (int tick_index = 0; tick_index < ticks; tick_index++) {
        hp_advance_ms(ms);
        hp_tick();
        hp_settle(100);
    }
}

static void seed_broker(const char *account)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtt://203.0.113.7:31883");
    fake_keep_seed("mqtt-link", "id", account);
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    fake_captime_provide_defaults();
    fake_captime_waiting();
}

/* The whole session, every topic it names, under the id; the announce says the account beside it. */
static void under_id(const char *ident)
{
    char topic[96];
    fake_mqtt_connect();
    snprintf(topic, sizeof topic, "disp/%s/dn/ctrl", ident);
    hp_eq_str(fake_mqtt_last_client_id(), ident, "the client id is the ident id");
    hp_eq_str(fake_mqtt_last_username(), "admin", "the login is the account");
    hp_eq_str(fake_mqtt_last_subscribe_topic(), topic, "the control channel is disp/<ident>/");
    hp_eq_str(cap_mqtt_id(), ident, "cap_mqtt's id is the ident id");
    snprintf(topic, sizeof topic, "disp/%s/up/announce", ident);
    const char *announce = fake_mqtt_published(topic, NULL, NULL);
    hp_check(announce && strstr(announce, "\"account\":\"admin\"") && strstr(announce, "\"ident\":\""),
             "the announce keeps the account beside the id");
    hp_eq_int(fake_mqtt_strays(), 0, "and not one client id, will, subscribe or publish is outside disp/<ident>/");
}

int main(void)
{
    char ident[CAP_IDENT_ID_LEN + 1], kept[64];

    /* A panel's first boot: link, no clock, no key. */
    seed_broker("admin");
    fake_mqtt_watch(FAKE_IDENT_ID);
    hp_check(hp_boot() == 0, "mqtt-link starts");
    run(5, 1000);
    hp_eq_int(fake_mqtt_init_calls(), 0, "without a key no client is built: the account is not a name to dial under");
    hp_eq_int(fake_mqtt_publish_count(), 0, "and nothing is published");
    hp_eq_str(cap_control_link_get(), "mqtt waiting for the identity", "and the settings sheet says it is waiting for its id");

    /* The clock arrives: the key is made, and the first thing the broker sees is the id. */
    fake_captime_answers(1800000000);
    run(70, 1000);
    hp_check(cap_ident_id(ident) == ESP_OK, "the key and its id are made once link and clock are up");
    hp_check(fake_mqtt_init_calls() == 1, "one client");
    run(1, 61000);
    fake_mqtt_watch(ident);   /* the fake key of a first boot is not the provisioned one: watch its id */
    under_id(ident);
    hp_check(cap_keep_get("mqtt-link", "ns", kept, sizeof kept) == ESP_OK && !strcmp(kept, ident),
             "the loader's copy of the id is kept");

    /* A reboot, and an older image's leftover grant for another key: neither moves the namespace. */
    cap_keep_set("mqtt-link", "ns", "00000000000000000000000000000000");
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    fake_mqtt_watch(ident);
    hp_eq_int(plug_start(plug_find("mqtt-link")), ESP_OK, "and starts again, as a reboot would");
    run(3, 1000);
    under_id(ident);
    hp_check(cap_keep_get("mqtt-link", "ns", kept, sizeof kept) == ESP_OK && !strcmp(kept, ident),
             "and the kept copy is corrected");
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    hp_eq_int(fake_mqtt_live_clients(), 0, "and leaks no client");

    return hp_done("mqtt-link names its session and topics by its key");
}
