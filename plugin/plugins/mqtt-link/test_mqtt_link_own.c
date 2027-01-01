/* @req SEC-72 @req UI-216
 *
 * A person's own MQTT server: the address and login as typed or as the setup page's server line gives them, and what it may
 * send. Every other topic is delivered by a server that was asked for none of them, and nothing happens.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_mqtt.h"
#include "esp_log.h"
#include "fakes.h"
#include "hostplug.h"
#include "plug.h"

static char s_down[64];   /* disp/<id>/dn/, on an own server with the id's first eight digits */

static int s_heard;
static void heard(const char *leaf, char *message, size_t length) { (void) leaf; (void) length; free(message); s_heard++; }

static void up(void)
{
    plug_stop(plug_find("mqtt-link"));
    plug_start(plug_find("mqtt-link"));
    for (int pass = 0; pass < 3; pass++) {
        hp_advance_ms(1000);
        hp_tick();
        hp_settle(100);
    }
    fake_mqtt_connect();
    hp_tick();
    hp_settle(100);
    snprintf(s_down, sizeof s_down, "disp/%s/dn/", cap_mqtt_id());
}

static void addresses(void)
{
    static const char *const typed[][2] = {
        {"192.168.1.20", "mqtt://192.168.1.20:1883"}, {"broker.local:1884", "mqtt://broker.local:1884"},
        {"mqtt://192.168.1.20", "mqtt://192.168.1.20:1883"}, {"MQTT://broker.local/", "mqtt://broker.local:1883"},
        {"mqtts://mqtt.example.org", "mqtts://mqtt.example.org:8883"}, {"mqtt.example.org:8883", "mqtts://mqtt.example.org:8883"},
        {"mqtts://mqtt.example.org:443", "mqtts://mqtt.example.org:443"},
        {"", NULL}, {"ws://192.168.1.20", NULL}, {"http://192.168.1.20", NULL}, {"192.168.1.20/path", NULL},
        {"user:secret@192.168.1.20", NULL}, {"192.168.1.20:0", NULL}, {"192.168.1.20:70000", NULL}, {"two words", NULL}};
    for (size_t index = 0; index < sizeof typed / sizeof typed[0]; index++) {
        char address[CAP_MQTT_ADDRESS_MAX] = "";
        bool taken = cap_mqtt_own_address(typed[index][0], address);
        hp_check(taken == (typed[index][1] != NULL) && (!taken || !strcmp(address, typed[index][1])),
                 "`%s` is read as %s (was: %s)", typed[index][0], typed[index][1] ? typed[index][1] : "no address",
                 taken ? address : "no address");
    }
}

/* Delivered to a panel of its own server and, to see that the delivery means something, to one of Home Assistant's. */
static int topics_answered(void)
{
    static const char *const closed[] = {"ctrl", "config/power", "config/time", "brightness", "confirm", "update", "out/relay",
                                         "claim", "login", "adopt", "verify", "fw/0", "future/topic", "lumilang", "lumilang/"};
    int before = s_heard, published = fake_mqtt_publish_count();
    for (size_t index = 0; index < sizeof closed / sizeof closed[0]; index++) {
        char topic[96];
        snprintf(topic, sizeof topic, "%s%s", s_down, closed[index]);
        fake_mqtt_deliver(topic, !strcmp(closed[index], "ctrl") ? "HEALTH" : "{}");
        hp_tick();
        hp_settle(100);
    }
    return s_heard - before + fake_mqtt_publish_count() - published;
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_captime_provide_defaults();
    fake_captime_waiting();
    fake_ident_provision();
    hp_boot();
    addresses();

    hp_check(cap_mqtt_own() == NULL, "no server kept is no own server");
    fake_keep_seed("mqtt-link", "cn", "name:home.example.org");
    fake_keep_seed_secret("mqtt-link", "claim", "left-over");
    hp_check(cap_mqtt_own_keep("mqtt://192.168.1.20:1883", "kitchen", "s3cret"), "a typed server is kept");
    hp_check(!fake_keep_peek("mqtt-link", "cn", NULL) && !fake_keep_peek("mqtt-link", "claim", NULL),
             "and nothing of an earlier server with it");
    cap_mqtt_subscribe("future/topic", 64, heard);
    cap_mqtt_subscribe("lumilang/theme", 64, heard);

    host_log_level = ESP_LOG_VERBOSE;
    hp_capture();
    int asked = fake_mqtt_subscribe_count();
    up();
    char *said = hp_uncapture();
    host_log_level = ESP_LOG_WARN;
    hp_check(said && strstr(said, "broker from keep") && !strstr(said, "s3cret"), "the log says where the server came from and never the password");
    free(said);
    hp_eq_str(fake_mqtt_last_uri(), "mqtt://192.168.1.20:1883", "it is dialled after a restart");
    hp_eq_str(fake_mqtt_last_username(), "kitchen", "with its user name");
    hp_check(cap_mqtt_own() && !strcmp(cap_mqtt_own(), "mqtt://192.168.1.20:1883"), "and told as an own server");
    hp_eq_int(fake_mqtt_subscribe_count() - asked, 1, "only the screen's topic is asked for");
    char announce[80];
    snprintf(announce, sizeof announce, "disp/%.8s/up/announce", FAKE_IDENT_ID);
    const char *told = fake_mqtt_published(announce, NULL, NULL);
    hp_check(told && !strstr(told, "kitchen"), "what the panel announces there has no user name");
    char theme[80];
    snprintf(theme, sizeof theme, "disp/%.8s/dn/lumilang/theme", FAKE_IDENT_ID);
    hp_eq_str(fake_mqtt_last_subscribe_topic(), theme, "the one under lumilang/, by the id's first eight digits");
    hp_eq_int(topics_answered(), 0, "no other topic does anything, though the server sends on all of them");
    int before = s_heard;
    fake_mqtt_deliver(theme, "{}");
    hp_eq_int(s_heard - before, 1, "what is the screen's arrives");

    hp_check(cap_mqtt_own_keep("mqtts://mqtt.example.org:8883", "", "ignored"), "a server with no login is kept");
    up();
    hp_eq_str(fake_mqtt_last_uri(), "mqtts://mqtt.example.org:8883", "an encrypted one is dialled");
    hp_check(!fake_mqtt_last_username()[0] && !fake_mqtt_last_had_password(), "with no login when none was typed");

    char line[] = "mqtt://kitchen:s3cret@192.168.1.30:1883", bare[] = "mqtt://192.168.1.31";
    hp_check(cap_mqtt_server_line_keep(line) && fake_keep_peek("mqtt-link", "own", NULL), "a server line with no claim is an own server's");
    char portless[] = "mqtt://kitchen:s3cret@192.168.1.30";
    hp_check(cap_mqtt_server_line_keep(portless), "it may leave the port out");
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "mqtt://192.168.1.30:1883", "which is then completed");
    hp_check(cap_mqtt_server_line_keep(bare), "a server line may have no login");
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "mqtt://192.168.1.31:1883", "then the address is completed");
    char linked[] = "ws://df-1:minted@192.168.1.10:8123/api/lumilang/mqtt#proof";
    hp_check(cap_mqtt_server_line_keep(linked) && !fake_keep_peek("mqtt-link", "own", NULL), "Home Assistant's install link is not");
    char socket[] = "ws://df-1:minted@192.168.1.10:8123/api/lumilang/mqtt";
    hp_check(!cap_mqtt_server_line_keep(socket) && !fake_keep_peek("mqtt-link", "own", NULL), "the same line without its # is refused, and the server kept stays");
    char path[] = "mqtt://kitchen:s3cret@192.168.1.30/x";
    hp_check(!cap_mqtt_server_line_keep(path), "an own server's address is checked with a login too");
    char unproved[] = "mqtt://df-1:minted@192.168.1.10:1883#";
    hp_check(cap_mqtt_server_line_keep(unproved) && !fake_keep_peek("mqtt-link", "own", NULL) && !fake_keep_peek("mqtt-link", "claim", NULL),
             "nor is one with no claim, which the setup page marks with an empty one");
    up();
    hp_check(cap_mqtt_own() == NULL, "nor is the server it names");
    hp_check(topics_answered() > 0, "and that one's topics are answered, so the silence above was the rule's");

    hp_check(cap_mqtt_own_keep("mqtt://192.168.1.20:1883", "kitchen", "s3cret"), "an own server again");
    fake_keep_seed_secret("mqtt-link", "claim", "proof");   /* an install link by cable, cut before its address */
    up();
    hp_check(cap_mqtt_own() != NULL, "a link by cable cut before its address leaves the typed server typed");
    hp_eq_int(topics_answered(), 0, "with none of Home Assistant's rights");
    told = fake_mqtt_published(announce, NULL, NULL);
    hp_check(told && !strstr(told, "proof"), "and it is not told the link's proof");
    fake_keep_seed("mqtt-link", "id", "df-1");
    fake_keep_seed("mqtt-link", "uri", "mqtt://192.168.1.10:1883");
    up();
    hp_check(cap_mqtt_own() == NULL && topics_answered() > 0, "with its address the link is whole, and Home Assistant's");
    return hp_done("mqtt-link lets a person's own server show designs and nothing else (plugin)");
}
