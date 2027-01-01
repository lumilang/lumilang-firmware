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

static bool tile(const char *start)
{
    char verb[64];
    snprintf(verb, sizeof verb, "open.lumilang-remote/%s\"", start);
    hp_open("launcher");
    const char *document = hp_doc();
    return document && strstr(document, verb);
}

static void says(const char *title, const char *detail, const char *what)
{
    const char *shown = hp_state_str("sys_title"), *line = hp_state_str("sys_detail");
    hp_check(shown && !strcmp(shown, title), "%s (was: %s)", what, shown ? shown : "(none)");
    hp_check(line && strstr(line, detail), "%s: its line (was: %s)", what, line ? line : "(none)");
}

static void tiles(void)
{
    hp_check(tile("home-assistant") && tile("mqtt"), "with no server both tiles show");
    hp_check(plug_open("lumilang-remote/mqtt") && plug_opened_by() && !strcmp(plug_opened_by(), "mqtt"), "a tile opens the app and names itself");
    pass();
    says("No MQTT server yet", "Tap Set up", "the MQTT tile's first screen");
    hp_open("launcher");
    plug_open("lumilang-remote/home-assistant");
    pass();
    says("Not paired yet", "Tap Pair", "the Home Assistant tile's");
    hp_check(plug_open("lumilang-remote/other") == NULL, "a start no tile has opens nothing");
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
    hp_check(tile("mqtt") && !tile("home-assistant"), "with an MQTT server kept only its tile is left");
    hp_open("lumilang-remote");
    pass();
    says("Connecting to MQTT…", "mqtt://192.168.1.20:1883", "the server that has not answered");
    hp_check(strstr(hp_state_str("sys_verb"), "remote.server") && !strcmp(hp_state_str("sys_key"), "Change"), "with a key to change it");
    fake_mqtt_connect();
    for (int second = 0; second < 7; second++) pass();
    char topic[80];
    snprintf(topic, sizeof topic, "disp/%.8s/dn/lumilang/doc", FAKE_IDENT_ID);
    says("Waiting for a design", topic, "connected, the whole topic");
    says("Waiting for a design", "not encrypted", "connected, that it is not encrypted");
    s_language = "de";
    hp_open("launcher");
    hp_open("lumilang-remote");
    pass();
    says("Wartet auf ein Design", "nicht verschlüsselt", "the same in German");

    char linked[] = "ws://df-1:minted@192.168.1.10:8123/api/lumilang/mqtt#proof";
    cap_mqtt_server_line_keep(linked);
    link_again();
    hp_check(tile("home-assistant") && !tile("mqtt"), "with Home Assistant kept only its tile is left");
    return hp_done("lumilang-remote's two tiles (plugin)");
}
