/* @req DEV-35
 *
 * Two panels sharing a broker username never share a session: the client id is the ident id once the key exists,
 * and the username only before it. The topics move to disp/<ident>/ only where the broker hands the probe back, in
 * that session, and leave it at once when it stops.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static void reboot(void)
{
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    hp_eq_int(plug_start(plug_find("mqtt-link")), ESP_OK, "and starts again, as a reboot would");
    run(2, 1000);
    fake_mqtt_connect();
}

static char *topic_of(char *out, size_t n, const char *ns, const char *leaf)
{
    snprintf(out, n, "disp/%s/%s", ns, leaf);
    return out;
}

/* One probe round answered (the broker granted disp/<ident>/) or not. */
static void probe_round(const char *ident, bool echoed)
{
    char probe[96];
    topic_of(probe, sizeof probe, ident, "up/probe");
    run(1, 61000);   /* the health tick publishes this round's nonce */
    const char *said = fake_mqtt_published(probe, NULL, NULL);
    hp_check(said != NULL, "a probe round publishes on disp/<ident>/up/probe");
    if (said && echoed) {
        char copy[32];
        snprintf(copy, sizeof copy, "%s", said);
        fake_mqtt_deliver(probe, copy);
    }
    run(1, 61000);   /* and the next one reads the verdict */
}

int main(void)
{
    char ident[CAP_IDENT_ID_LEN + 1], topic[96], kept[64];

    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtt://203.0.113.7:31883");
    fake_keep_seed("mqtt-link", "id", "admin");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    fake_captime_provide_defaults();
    fake_captime_waiting();

    /* No key yet: the username is all the panel has, so it is the session's name too. */
    hp_check(hp_boot() == 0, "mqtt-link starts");
    run(2, 1000);
    hp_eq_str(fake_mqtt_last_client_id(), "admin", "before the key the client id is the username");
    fake_mqtt_connect();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/admin/dn/ctrl", "and the topics are the username's");

    /* The first key of the panel's life: the session moves to the ident id at once. */
    int inits = fake_mqtt_init_calls();
    fake_captime_answers(1800000000);
    run(70, 1000);
    hp_check(cap_ident_id(ident) == ESP_OK, "the key and its id are made once link and clock are up");
    hp_check(fake_mqtt_init_calls() > inits, "the client is built again");
    hp_eq_str(fake_mqtt_last_client_id(), ident, "under the ident id as its client id");
    hp_eq_str(fake_mqtt_last_username(), "admin", "still logging in as the username");
    hp_eq_int(fake_mqtt_live_clients(), 1, "the old client is gone");
    fake_mqtt_connect();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/admin/dn/ctrl", "the topics stay until the broker grants more");
    const char *ann = fake_mqtt_published("disp/admin/up/announce", NULL, NULL);
    hp_check(ann && strstr(ann, "\"id\":\"admin\"") && strstr(ann, "\"account\":\"admin\"") && strstr(ann, ident),
             "the announce names the namespace, the username as its account, and the ident id");

    /* A broker that does not hand the probe back grants nothing; nothing is kept. */
    probe_round(ident, false);
    probe_round(ident, false);
    hp_check(cap_keep_get("mqtt-link", "ns", kept, sizeof kept) != ESP_OK, "no echo: no grant kept");

    /* One that does: kept, and this session dials again under it with no restart. */
    inits = fake_mqtt_init_calls();
    probe_round(ident, true);
    hp_check(cap_keep_get("mqtt-link", "ns", kept, sizeof kept) == ESP_OK && strcmp(kept, ident) == 0,
             "an echo keeps the grant for the ident id");
    run(2, 1000);
    hp_check(fake_mqtt_init_calls() > inits, "and the client is built again");
    hp_eq_str(cap_mqtt_id(), ident, "under the ident id as its namespace");
    fake_mqtt_connect();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), topic_of(topic, sizeof topic, ident, "dn/ctrl"),
              "and answers under disp/<ident>/");
    ann = fake_mqtt_published(topic_of(topic, sizeof topic, ident, "up/announce"), NULL, NULL);
    snprintf(topic, sizeof topic, "\"id\":\"%s\"", ident);
    hp_check(ann && strstr(ann, topic), "the announce says the ident id as its id");

    reboot();
    hp_eq_str(fake_mqtt_last_client_id(), ident, "the next boot dials as the ident id");
    hp_eq_str(fake_mqtt_last_username(), "admin", "with the same credential");
    hp_eq_str(fake_mqtt_last_subscribe_topic(), topic_of(topic, sizeof topic, ident, "dn/ctrl"),
              "and answers under disp/<ident>/");
    hp_eq_str(cap_mqtt_id(), ident, "cap_mqtt's id is the namespace");
    hp_eq_str(fake_mqtt_will_topic(), topic_of(topic, sizeof topic, ident, "up/status"), "the will too");
    ann = fake_mqtt_published(topic_of(topic, sizeof topic, ident, "up/announce"), NULL, NULL);
    hp_check(ann && strstr(ann, "\"account\":\"admin\""), "the announce under the ident id names its account");

    /* Granted under the ident id: the username's retained topics are emptied, once. */
    probe_round(ident, true);
    int retain = 0;
    const char *old = fake_mqtt_published("disp/admin/up/status", NULL, &retain);
    hp_check(old && old[0] == '\0' && retain == 1, "the username's retained status is emptied");
    old = fake_mqtt_published("disp/admin/up/lumilang/theme", NULL, &retain);
    hp_check(old && old[0] == '\0' && retain == 1, "and its retained lumilang theme");
    hp_check(cap_keep_get("mqtt-link", "moved", kept, sizeof kept) == ESP_OK && strcmp(kept, ident) == 0,
             "and that is recorded, so it is done once");

    /* The grant withdrawn: one lost echo moves nothing; two rounds without one take the panel back under its
     * username and forget the grant. */
    inits = fake_mqtt_init_calls();
    probe_round(ident, false);
    hp_eq_int(fake_mqtt_init_calls(), inits, "one round without an echo moves nothing");
    probe_round(ident, false);
    run(2, 1000);
    hp_check(fake_mqtt_init_calls() > inits, "a namespace not granted for two rounds is left at once");
    hp_check(cap_keep_get("mqtt-link", "ns", kept, sizeof kept) != ESP_OK, "and the grant is forgotten");
    fake_mqtt_connect();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/admin/dn/ctrl", "the panel is reachable under its username");
    hp_eq_str(fake_mqtt_last_client_id(), ident, "still under its own session name");

    /* A grant kept for another key does not move a new one. */
    cap_keep_set("mqtt-link", "ns", "00000000000000000000000000000000");
    reboot();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/admin/dn/ctrl", "a grant for another id moves nothing");

    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    hp_eq_int(fake_mqtt_live_clients(), 0, "and leaks no client");
    return hp_done("mqtt-link names its session and topics by its key");
}
