/* @req PWR-2
 * @req PWR-3
 * @req PWR-8
 *
 * A panel that sleeps keeps its session and subscribes at QoS 0; a resumed wake leaves its retained presence alone; the
 * link tells the core how far the wake has got, hands it the retained power settings, and says `sleeping` before a clean stop.
 * A panel that stays awake has its power report published while connected, on its own id (PWR-8).
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

/* The core's side of the capability, as the panel answers it. */
static int s_kind = CAP_CONTROL_SLEEP_FIRST;
static int s_events[3];
static char s_config[200];
bool core_power_config(const char *json, size_t length);
int core_sleep_kind(void);
void core_link_event(int event);

int core_sleep_kind(void) { return s_kind; }
void core_link_event(int event) { s_events[event]++; }
bool core_power_config(const char *json, size_t length)
{
    snprintf(s_config, sizeof s_config, "%.*s", (int) length, json);
    return true;
}

static void run(int ticks, int ms)
{
    for (int tick_index = 0; tick_index < ticks; tick_index++) {
        hp_advance_ms(ms);
        hp_tick();
        hp_settle(100);
    }
}

static void topic(char *out, size_t size, const char *leaf)
{
    snprintf(out, size, "disp/%s/up/%s", cap_mqtt_id(), leaf);
}

static void first_wake(void)
{
    hp_check(hp_boot() == 0, "mqtt-link starts");
    run(3, 1000);
    hp_check(fake_mqtt_keeps_session(), "a panel that sleeps asks the broker to keep its session");
    fake_mqtt_connect();
    char announce[96];
    topic(announce, sizeof announce, "announce");
    hp_check(fake_mqtt_published(announce, NULL, NULL) != NULL, "a first wake announces itself");
    hp_check(s_events[CAP_CONTROL_LINK_UP] == 1, "and tells the core the session is up");
    char subscribed[96];
    snprintf(subscribed, sizeof subscribed, "disp/%s/dn/config/power", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(subscribed), 0, "a subscription is QoS 0: no backlog while it sleeps");
    fake_mqtt_subscribed();
    hp_check(s_events[CAP_CONTROL_LINK_SUBSCRIBED] == 1, "and when the broker answered them");
    char power[96];
    topic(power, sizeof power, "power");
    hp_check(fake_mqtt_published(power, NULL, NULL) == NULL, "no power report before the core asks");

    const char config[] = "{\"sleep\":\"deep\",\"interval_s\":600}";
    char leaf[96];
    snprintf(leaf, sizeof leaf, "disp/%s/dn/config/power", cap_mqtt_id());
    fake_mqtt_deliver_retained(leaf, config);
    hp_check(!strcmp(s_config, config), "the retained power settings go to the core whole");
    hp_check(s_events[CAP_CONTROL_LINK_MESSAGE] == 1, "and count as a message");

    const char report[] = "{\"mode\":\"deep\"}";
    hp_check(cap_control_goodbye(report, sizeof report - 1), "the core can say goodbye");
    int qos = -1, retain = -1;
    const char *said = fake_mqtt_published(power, &qos, &retain);
    hp_check(said && !strcmp(said, report) && qos == 1 && retain == 1, "the report goes out retained at QoS 1");
    char status[96];
    topic(status, sizeof status, "status");
    said = fake_mqtt_published(status, &qos, &retain);
    hp_check(said && !strcmp(said, "sleeping") && retain == 1, "and the status is retained `sleeping`");
    hp_check(!fake_mqtt_running(), "the client is stopped, which sends the DISCONNECT that keeps the will unsaid");
}

static void resumed_wake(void)
{
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    s_kind = CAP_CONTROL_SLEEP_RESUMED;
    hp_eq_int(plug_start(plug_find("mqtt-link")), ESP_OK, "and starts again, as a wake would");
    run(3, 1000);
    int before = fake_mqtt_publish_count();
    fake_mqtt_connect_resumed();
    char status[96];
    topic(status, sizeof status, "status");
    const char *online = fake_mqtt_published(status, NULL, NULL);
    hp_check(online && !strcmp(online, "online"), "a resumed wake is `online` while it is awake");
    hp_eq_int(fake_mqtt_publish_count() - before, 1, "and says nothing else: not the announce, the device or the fingerprint");
}

static void resumed_without_session(void)
{
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    hp_eq_int(plug_start(plug_find("mqtt-link")), ESP_OK, "and starts again, the broker having lost the session");
    run(3, 1000);
    fake_mqtt_connect();
    char announce[96];
    topic(announce, sizeof announce, "announce");
    hp_check(fake_mqtt_published(announce, NULL, NULL) != NULL, "a resumed wake that lost its session says it all again");
}

static void awake_panel(void)
{
    s_kind = CAP_CONTROL_SLEEP_NONE;
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    hp_eq_int(plug_start(plug_find("mqtt-link")), ESP_OK, "and starts again on a panel that never sleeps");
    run(3, 1000);
    hp_check(!fake_mqtt_keeps_session(), "a panel that never sleeps starts a clean session, as before");
    const char report[] = "{\"mode\":\"off\",\"batt\":{\"mv\":7420,\"pct\":17,\"ma\":-128}}";
    hp_check(!cap_control_power_report(report, sizeof report - 1), "its power report is refused before the session is up, so the core offers it again");
    fake_mqtt_connect();
    char subscribed[96];
    snprintf(subscribed, sizeof subscribed, "disp/%s/dn/config/power", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(subscribed), 1, "and subscribes at QoS 1, as before");
    hp_check(cap_control_power_report(report, sizeof report - 1), "once connected the report goes");
    handed_off();
    char power[96];
    topic(power, sizeof power, "power");
    int qos = -1, retain = -1;
    const char *said = fake_mqtt_published(power, &qos, &retain);
    hp_check(said && !strcmp(said, report) && qos == 1 && retain == 1, "retained at QoS 1 on disp/<id>/up/power");
    hp_check(strncmp(power, "disp/admin/", 11) != 0 && strstr(power, cap_mqtt_id()), "the topic carries the panel's id, never the login's name");
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    hp_check(!cap_control_power_report(report, sizeof report - 1), "a stopped link takes no report");
}

int main(void)
{
    provision_plaintext_broker();

    first_wake();
    resumed_wake();
    resumed_without_session();
    awake_panel();
    return hp_done("mqtt-link serves a panel that sleeps (plugin)");
}
