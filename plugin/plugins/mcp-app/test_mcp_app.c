/* @req SEC-29. The MCP app over the real mcp-link in the plugin runtime, against a scripted broker: nothing is dialed before a person
 * opens the app, the code it then shows, and that closing it ends the connection. The exchange itself is plugin/test/test_mcp_link.py's.
 *
 *     python3 plugin/host/harness.py test mcp-app
 */
/* host-def: -UMQTT_LINK_URI */
/* host-def: -UMCP_PAIRING_ADDRESS */
/* host-def: -DMCP_PAIRING_ADDRESS="mqtts://pair.example.org:8884" */
#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"
#include "plug.h"

static void ticks(int count)
{
    for (int index = 0; index < count; index++) {
        hp_advance_ms(110);
        hp_tick();
        hp_pump();
    }
}

/* The nonce of the window the panel asked for last. */
static void nonce_read(char nonce[33])
{
    const char *said = fake_mqtt_last_publish_payload(), *at = strstr(said, "\"n\":\"");
    snprintf(nonce, 33, "%s", at ? at + 5 : "");
}

int main(void)
{
    char nonce[33], message[128], topic[80];
    fake_tcp_set_up(ESP_OK);
    fake_captime_answers(1798300000);
    hp_eq_int(hp_boot(), 0, "every plugin starts");
    ticks(30);
    hp_eq_int(fake_mqtt_init_calls(), 0, "a panel nobody paired dials nothing");
    hp_check(hp_open("mcp-app") != NULL, "the app opens");
    ticks(20);
    hp_eq_str(fake_mqtt_last_uri(), "mqtts://pair.example.org:8884", "it dials the pairing listener");
    hp_eq_str(fake_mqtt_last_username(), "pair", "as the pairing user");
    hp_check(!strncmp(fake_mqtt_last_client_id(), "pair-", 5) && strlen(fake_mqtt_last_client_id()) == 37, "under a fresh name");
    fake_mqtt_connect();
    snprintf(topic, sizeof topic, "pair/%s/dn", fake_mqtt_last_client_id());
    hp_eq_str(fake_mqtt_last_subscribe_topic(), topic, "it hears its own topic alone");
    fake_mqtt_subscribed();
    ticks(20);
    hp_check(strstr(fake_mqtt_last_publish_payload(), "\"t\":\"open\"") != NULL, "it asks for a window");
    nonce_read(nonce);
    snprintf(message, sizeof message, "{\"t\":\"window\",\"n\":\"%s\",\"name\":\"7K2\"}", nonce);
    fake_mqtt_deliver(topic, message);
    ticks(20);
    hp_check(strstr(hp_state(), "\"code\":\"7K2") != NULL, "the code is on the glass");
    hp_eq_int(fake_mqtt_last_publish_retain(), 0, "nothing is retained");
    int calls = fake_mqtt_init_calls();
    fake_mqtt_disconnect();
    ticks(30);
    hp_eq_int(fake_mqtt_init_calls(), calls + 1, "a lost connection is dialed again");
    hp_eq_int(fake_mqtt_live_clients(), 1, "by one client");
    plug_leave_front();
    ticks(20);
    hp_eq_int(fake_mqtt_live_clients(), 0, "and with it the connection");
    return hp_done("mcp-app over mcp-link (plugin)");
}
