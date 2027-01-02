/* @req DEV-18
 *
 * An `online` the broker never acknowledged is said again with the health tick; an acknowledged one is said once, and a
 * sleeper says nothing again.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

static void (*s_watcher)(void);
static int  s_sleep_kind;

void presence_watcher_set(void (*watcher)(void));
void presence_watcher_set(void (*watcher)(void))
{
    s_watcher = watcher;
}

bool ctrl_health(char *out, size_t size);   // namecheck: ok the core's function this double replaces
bool ctrl_health(char *out, size_t size)    // namecheck: ok the core's function this double replaces
{
    return (size_t) snprintf(out, size, "{\"up_ms\":1}") < size;
}

int core_sleep_kind(void);
int core_sleep_kind(void)   // namecheck: ok the core's function this double replaces
{
    return s_sleep_kind;
}

static int s_mark, s_said;

/* The `online`s handed to the client since the connect, arrived or not; asked often enough for the fake's last eight. */
static int said(void)
{
    for (int back = 0; back < fake_mqtt_publish_count() - s_mark && back < 8; back++) {
        const char *topic = "";
        const char *payload = fake_mqtt_publish_back(back, &topic);
        s_said += payload && !strcmp(payload, "online") && strstr(topic, "/up/status");
    }
    s_mark = fake_mqtt_publish_count();
    return s_said;
}

static void connect(bool lost)
{
    provision_plaintext_broker();
    hp_check(hp_boot() == 0, "mqtt-link starts");
    for (int pass = 0; pass < 3; pass++) {
        hp_advance_ms(1000);
        hp_tick();
        hp_settle(100);
    }
    s_said = 0;
    s_mark = fake_mqtt_publish_count();
    fake_mqtt_outbox_model(50);
    fake_mqtt_link_drops(lost);
    fake_mqtt_connect();
    handed_off();
    fake_mqtt_run_ms(200);
    fake_mqtt_link_drops(false);
}

/* The health the display's change sends, and what comes of it. */
static void health(void)
{
    s_watcher();
    handed_off();
    fake_mqtt_run_ms(5000);
}

int main(void)
{
    connect(false);
    health();
    hp_eq_int(said(), 1, "an acknowledged online is said once");

    connect(true);
    hp_eq_int(said(), 1, "the first online leaves, and never arrives");
    health();
    hp_eq_int(said(), 2, "the next health says it again");
    health();
    hp_eq_int(said(), 2, "and no more once the broker acknowledged it");

    s_sleep_kind = 1;
    connect(true);
    health();
    hp_eq_int(said(), 1, "a sleeper says it on connect only, so its `sleeping` stands");
    return hp_done("mqtt-link says its online again until the broker has it (plugin)");
}
