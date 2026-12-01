/* @req DEV-42
 *
 * A core with outputs: mqtt-link subscribes to dn/out/+, says up/out retained on connect and again each time the core
 * says an output moved, and hands each command to the core with the broker's retained flag. A topic a level deeper is
 * nobody's. test_mqtt_link_outputs_none.c holds the core with none.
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

static void (*s_watcher)(void);
static char s_document[CAP_CONTROL_OUTPUTS_MAX] = "{\"v\":1,\"out\":{\"relay1\":{\"k\":\"relay\",\"on\":false}}}";
static char s_name[32], s_json[100];
static int s_calls, s_retained;

bool control_outputs_document(char *out, size_t size);
void outputs_watcher_set(void (*watcher)(void));
bool control_output_command(const char *name, const char *json, bool retained);

bool control_outputs_document(char *out, size_t size)
{
    return (size_t) snprintf(out, size, "%s", s_document) < size;
}

void outputs_watcher_set(void (*watcher)(void))
{
    s_watcher = watcher;
}

bool control_output_command(const char *name, const char *json, bool retained)
{
    snprintf(s_name, sizeof s_name, "%s", name);
    snprintf(s_json, sizeof s_json, "%s", json);
    s_retained = retained;
    s_calls++;
    return true;
}

int main(void)
{
    connect_link();
    hp_check(s_watcher != NULL, "mqtt-link asks to hear of an output that moves");
    char topic[96], up[96];
    snprintf(topic, sizeof topic, "disp/%s/dn/out/+", cap_mqtt_id());
    snprintf(up, sizeof up, "disp/%s/up/out", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(topic), 1, "dn/out/+ is subscribed at QoS 1");
    int qos = -1, retain = -1;
    const char *said = fake_mqtt_published(up, &qos, &retain);
    hp_check(said && !strcmp(said, s_document) && retain == 1 && qos == 1, "up/out goes out retained on connect, as the core wrote it");

    int before = fake_mqtt_publish_count();
    snprintf(s_document, sizeof s_document, "{\"v\":1,\"out\":{\"relay1\":{\"k\":\"relay\",\"on\":true}}}");
    s_watcher();
    handed_off();
    said = fake_mqtt_published(up, &qos, &retain);
    hp_check(fake_mqtt_publish_count() == before + 1 && said && strstr(said, "\"on\":true") && retain == 1, "an output that moved is said again, retained");

    char command[96];
    snprintf(command, sizeof command, "disp/%s/dn/out/relay1", cap_mqtt_id());
    fake_mqtt_deliver(command, "{\"on\":false}");
    hp_check(s_calls == 1 && !strcmp(s_name, "relay1") && !strcmp(s_json, "{\"on\":false}") && !s_retained, "a command reaches the core under its name");
    fake_mqtt_deliver_retained(command, "{\"on\":true}");
    hp_check(s_calls == 2 && s_retained, "a retained one arrives flagged retained");
    snprintf(command, sizeof command, "disp/%s/dn/out/relay1/extra", cap_mqtt_id());
    fake_mqtt_deliver(command, "{\"on\":true}");
    snprintf(command, sizeof command, "disp/%s/dn/out/", cap_mqtt_id());
    fake_mqtt_deliver(command, "{\"on\":true}");
    hp_eq_int(s_calls, 2, "a topic a level deeper, or with no name, is nobody's");
    snprintf(command, sizeof command, "disp/%s/dn/out/averyveryveryveryveryverylongoutputname", cap_mqtt_id());
    fake_mqtt_deliver(command, "{\"on\":true}");
    hp_eq_int(s_calls, 2, "and so is a name longer than a leaf may be");
    int notes = fake_control_note_count();
    fake_mqtt_deliver(command, "HEALTH");
    snprintf(command, sizeof command, "disp/%s/dn/out/relay1/extra", cap_mqtt_id());
    fake_mqtt_deliver(command, "HEALTH");
    hp_eq_int(fake_control_note_count(), notes, "and no other topic carries a control line");
    snprintf(command, sizeof command, "disp/%s/dn/ctrl", cap_mqtt_id());
    fake_mqtt_deliver(command, "HEALTH");
    hp_eq_int(fake_control_note_count(), notes + 1, "dn/ctrl does");
    snprintf(command, sizeof command, "disp/%s/dn/out/led", cap_mqtt_id());
    char big[200];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    fake_mqtt_deliver(command, big);
    hp_eq_int(s_calls, 2, "a command over 95 bytes is dropped before the core sees it");
    return hp_done("mqtt-link carries the outputs (plugin)");
}
