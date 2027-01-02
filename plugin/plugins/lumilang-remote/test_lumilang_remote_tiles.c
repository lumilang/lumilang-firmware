/* @req PLG-196 @req UI-216
 *
 * Two tiles for one app: each opens it with its own words, and once a server is kept only that server's tile is left.
 *
 *     python3 plugin/host/harness.py test lumilang-remote --with launcher --with calculator
 */
/* host-def: -UMQTT_LINK_URI */
#include <stdio.h>
#include <string.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "plug.h"
#include "test_lumilang_remote_common.h"

static const char *s_language = "en";
const char *plug_language(void) { return s_language; }

static void link_again(void)
{
    plug_stop(plug_find("mqtt-link"));
    plug_start(plug_find("mqtt-link"));
    pass();
}

enum { HOME_ASSISTANT, MQTT };
static bool tile(int number)
{
    char verb[64];
    snprintf(verb, sizeof verb, number ? "open.lumilang-remote_%d\"" : "open.lumilang-remote\"", number);
    hp_open("launcher");
    const char *document = hp_doc();
    return document && strstr(document, verb);
}

static void shows(const char *key, const char *part, const char *what)
{
    const char *shown = hp_state_str(key);
    hp_check(shown && strstr(shown, part), "%s (was: %s)", what, shown ? shown : "(none)");
}

static void says(const char *title, const char *detail, const char *what)
{
    shows("sys_title", title, what);
    shows("sys_detail", detail, what);
}

static void tiles(void)
{
    hp_check(tile(HOME_ASSISTANT) && tile(MQTT), "with no server both tiles show");
    hp_check(plug_open("lumilang-remote_1") && plug_opened_tile() == MQTT, "a tile opens the app and names itself");
    pass();
    says("No MQTT server yet", "Tap Set up", "the MQTT tile's first screen");
    hp_open("launcher");
    plug_open("lumilang-remote");
    pass();
    says("Not paired yet", "Tap Pair", "the Home Assistant tile's");
    hp_check(plug_open("calculator_1") == NULL, "an app with one tile has no second");
}

int main(void)
{
    fake_reset_all();
    fake_captime_provide_defaults();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    pass();
    if (!plug_find("launcher")) {
        hp_skip("the set has no home screen: run with --with launcher");
        return hp_done("lumilang-remote's two tiles (plugin)");
    }
    tiles();

    cap_mqtt_own_keep("mqtt://192.168.1.20:1883", "kitchen", "s3cret");
    link_again();
    hp_check(tile(MQTT) && !tile(HOME_ASSISTANT), "with an MQTT server kept only its tile is left");
    hp_open("lumilang-remote");
    pass();
    says("Connecting to MQTT…", "mqtt://192.168.1.20:1883", "the server that has not answered");
    shows("sys_verb", "remote.server", "with a key");
    shows("sys_key", "Change", "to change it");
    fake_mqtt_connect();
    for (int second = 0; second < 7; second++) pass();
    char topic[80];
    snprintf(topic, sizeof topic, "disp/%.8s/dn/lumilang/doc", FAKE_IDENT_ID);
    says("Waiting for a design", topic, "connected, the whole topic");
    says("Waiting for a design", "\nNot encrypted", "connected, that it is not encrypted");
    hp_check(plug_script_barred(), "its design runs no script");
    hp_check(!plug_open("lumilang-remote_1x") && !plug_open("lumilang-remote_x"), "only one digit names a tile");
    hp_open("launcher");
    hp_check(!plug_script_barred(), "another app's is not barred");
    s_language = "de";
    hp_open("launcher");
    hp_open("lumilang-remote");
    pass();
    says("Wartet auf ein Design", "\nNicht verschlüsselt", "the same in German");

    cap_mqtt_own_keep("mqtts://mqtt.example.org:8883", "", "");
    link_again();
    hp_open("lumilang-remote");
    pass();
    fake_mqtt_handshake_flags(0x2700, 0x08);   /* mbedTLS: the check failed, no authority vouches for it */
    pass();
    says("Server nicht bestätigt", "Ein eigenes geht nicht.", "a private certificate is refused in plain words");
    shows("sys_key", "Ändern", "with the key that changes the address");

    char linked[] = "ws://df-1:minted@192.168.1.10:8123/api/lumilang/mqtt#proof";
    cap_mqtt_server_line_keep(linked);
    link_again();
    hp_check(tile(HOME_ASSISTANT) && !tile(MQTT), "with Home Assistant kept only its tile is left");
    hp_open("lumilang-remote");
    hp_check(!plug_script_barred(), "a design from Home Assistant runs its script as before");
    return hp_done("lumilang-remote's two tiles (plugin)");
}
