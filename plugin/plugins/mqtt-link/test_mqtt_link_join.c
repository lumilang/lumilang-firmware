/* @req PROV-2 @req SEC-36
 * A panel with no server: the browse lists servers by name, a pick opens a guest session that announces a nonce and
 * listens on dn/adopt only, the code reaches no message, one proof per code, a verified answer keeps the login and the
 * panel dials as itself. With no server found it keeps looking and takes a typed address; every state offers a step.
 * A panel with a server never opens a join (test_mqtt_link_keep.c and the others carry the build's broker).
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
/* host-def: -UMQTT_LINK_URI */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "plug.h"

#define DOWN "disp/" FAKE_IDENT_ID "/dn/adopt"
#define SPELLED "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"   /* fake_join.c's matching MAC */
#define ANSWER SPELLED ".{\"v\":1,\"server\":\"a1b2\",\"uri\":\"mqtt://192.168.1.20:1884\",\"login\":\"panel_a\"," \
               "\"password\":\"pw\",\"key\":\"" SPELLED "\"}"

#define UP "disp/" FAKE_IDENT_ID "/up/adopt"

static char s_state[1536];

/* The screen's state, as the core's setup screen reads it. */
static bool status(void)
{
    return cap_mqtt_join_state(s_state, sizeof s_state, "row.", "");
}

static bool says(const char *text)
{
    return strstr(s_state, text) != NULL;
}

static void ticks(int count)
{
    for (int index = 0; index < count; index++) {
        hp_advance_ms(250);
        hp_tick();
        hp_pump();
    }
}

/* The code the glass shows, read off the status. */
static void code_read(char code[7])
{
    const char *lead = strstr(s_state, "code in Home: ");
    code[0] = '\0';
    if (lead) {
        lead += strlen("code in Home: ");
        snprintf(code, 7, "%.3s%.3s", lead, lead + 4);
    }
}

static char s_code[7];
static int s_changes;

static void count_change(void)
{
    s_changes++;
}

static const char *s_announce;

/* A panel with no server kept, booted afresh: the last case's link goes before its fakes are reset. */
static void fresh_boot(void)
{
    const plug_entry_t *running = plug_find("mqtt-link");
    if (running) {
        plug_stop(running);
    }
    fake_reset_all();
    fake_join_reset();
    fake_tcp_set_up(ESP_OK);
    fake_ident_provision();
    hp_boot();
    ticks(2);
}

/* mDNS blocked or another subnet: no server answers, the screen says so and offers the address, keeps looking, and a
 * typed address reaches the server as a found one would. */
static void nothing_found(void)
{
    fresh_boot();
    hp_check(cap_mqtt_join_open() && status() && says("\"go\":\"Type the address\"") && says("\"typing\":0") &&
             !says("port"), "no server kept: the join is open, the address field waits behind its button");
    hp_eq_int(fake_mqtt_init_calls(), 0, "and the panel dials nothing until a server is chosen");
    hp_check(cap_mqtt_join_step("look", NULL), "the setup screen asks for a browse");
    ticks(4);
    hp_check(status() && says("No server found yet. The panel keeps looking.") && says("\"go\":\"Type the address\"") &&
             says("\"skip\":\"Not now\""), "nothing found: it says so and offers the address and Not now");
    fake_join_answer("a1b2", "Home", "mqtt://192.168.1.20:1883");
    ticks(44);
    hp_eq_int(fake_join_browses(), 2, "it looks again by itself");
    hp_check(status() && says("{\"label\":\"Home\",\"verb\":\"row.0\"}"), "and a server that answers late is listed");
    hp_check(cap_mqtt_join_step("again", NULL) && status() && says("\"typing\":1") && !says("\"go\""),
             "Type the address opens the field");
    hp_check(cap_mqtt_join_step("type", "192.168.1.21"), "a typed address is taken");
    ticks(2);
    hp_eq_str(fake_mqtt_last_uri(), "mqtt://192.168.1.21:1883", "and dialed as a guest, as a found server is");
    hp_eq_str(fake_mqtt_last_username(), "guest", "as guest");
    hp_check(cap_mqtt_join_step("skip", NULL) && status() && says("\"go\":\"Type the address\""),
             "Not now leaves a join that can start again");
}

/* A panel with no server: the browse lists two servers by name. */
static void browse(void)
{
    fresh_boot();
    fake_join_answer("a1b2", "Home", "mqtt://192.168.1.20:1883");
    fake_join_answer("c3d4", "Cabin", "ws://192.168.1.30:8123/api/lumilang/mqtt");
    fake_join_answer("a1b2", "Home", "mqtt://192.168.1.20:1883");

    cap_mqtt_join_watch(count_change);
    hp_check(cap_mqtt_join_step("look", NULL), "the setup screen asks for a browse");
    hp_check(status() && says("Looking for your server") && says("\"go\":\"Type the address\""),
             "and says it looks, the address still offered");
    hp_check(!cap_mqtt_join_step("look", NULL), "a second look while one runs is refused");
    ticks(4);
    hp_eq_int(fake_join_browses(), 1, "one browse ran");
    hp_check(s_changes >= 1, "the screen heard that the browse moved on");
    hp_check(status() && says("Tap your server.") && says("\"rows\":[{\"label\":\"Home\",\"verb\":\"row.0\"},"
                                                          "{\"label\":\"Cabin\",\"verb\":\"row.1\"}]"),
             "one row by name for each server and address, each with its pick");
    hp_check(!cap_mqtt_join_state(s_state, 40, "row.", ""), "a state that does not fit is refused, not cut");
    status();
}

/* A pick opens the guest session to Home: as guest, under the panel's id, listening on dn/adopt alone. */
static void pick(void)
{
    int heard = s_changes;
    hp_check(!cap_mqtt_join_step("pick.2", NULL), "there is no third row");
    hp_check(!cap_mqtt_join_step("type", "a b") && !cap_mqtt_join_step("type", NULL),
             "a typed address that is none chooses nothing");
    hp_check(cap_mqtt_join_step("pick.0", NULL), "Home is chosen");
    ticks(2);
    hp_eq_str(fake_mqtt_last_uri(), "mqtt://192.168.1.20:1883", "the guest session dials Home's broker");
    hp_eq_str(fake_mqtt_last_username(), "guest", "as guest");
    hp_check(!fake_mqtt_last_had_password(), "with no password");
    hp_eq_str(fake_mqtt_last_client_id(), FAKE_IDENT_ID, "under the panel's own id");
    hp_check(fake_mqtt_will_topic() == NULL || !fake_mqtt_will_topic()[0], "and leaves no will a guest may not publish");
    fake_mqtt_disconnect();
    hp_check(status() && says("This panel cannot reach Home.") && says("\"go\":\"Type the address\"") &&
             says("\"label\":\"Cabin\""), "a broker that does not answer is said so, with the other servers and the address");
    fake_mqtt_connect();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), DOWN, "it listens on dn/adopt");
    hp_eq_int(fake_mqtt_subscribe_count(), 1, "and nothing else");
    int retain = -1;
    const char *announce = s_announce = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/announce", NULL, &retain);
    hp_check(announce && !strncmp(announce, "{\"adopt\":\"", 10) && strlen(announce) > 27 && announce[26] == '"',
             "the announce opens with a 16-digit nonce");
    hp_eq_int(retain, 0, "and is not retained");
    hp_check(announce && strstr(announce, "\"account\":\"guest\""), "it names the guest account");
    ticks(1);
    hp_check(status() && says("Enter this code in Home: "), "the glass asks for the code in Home");
    hp_check(s_changes > heard, "and the screen heard each step");
    code_read(s_code);
    hp_eq_int((long) strlen(s_code), 6, "six digits");
    hp_check(announce && !strstr(announce, s_code), "the announce does not carry the code");
}

/* One proof per code: the first challenge is answered with a proof that never names the code; a second challenge, a
 * `wrong` or a refused login draws a new code and nonce, so no proof of a code that stays on the glass goes out twice.
 * A retained message is no answer. */
static void one_proof_per_code(void)
{
    fake_mqtt_deliver_retained(DOWN, "c.00112233445566778899aabbccddeeff");
    hp_check(fake_mqtt_published(UP, NULL, NULL) == NULL, "a retained dn/adopt is no answer");
    fake_mqtt_deliver(DOWN, "c.00112233445566778899aabbccddeeff");
    const char *proof = fake_mqtt_published(UP, NULL, NULL);
    hp_check(proof && !strncmp(proof, "{\"proof\":\"", 10) && strlen(proof) == 76 && !strstr(proof, s_code),
             "a challenge is answered with a 64-hex proof, not the code");
    int published = fake_mqtt_publish_count();
    fake_mqtt_deliver(DOWN, "c.ffeeddccbbaa99887766554433221100");
    hp_eq_int(fake_mqtt_publish_count(), published + 1, "a second challenge gets no proof, only the new announce");
    ticks(1);
    char renewed_code[7];
    hp_check(status() && says("That code did not match. Enter this new code in Home: "), "the glass shows a new code");
    code_read(renewed_code);
    hp_eq_int((long) strlen(renewed_code), 6, "of six digits");
    const char *renewed = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/announce", NULL, NULL);
    hp_check(renewed && s_announce && strncmp(renewed, s_announce, 26), "and announces a new nonce");
    fake_mqtt_deliver(DOWN, "c.00112233445566778899aabbccddeeff");
    hp_check(fake_mqtt_published(UP, NULL, NULL) != proof, "the new code is proved once");
    fake_mqtt_deliver(DOWN, "wrong");
    ticks(1);
    char after_wrong[7];
    status();
    code_read(after_wrong);
    hp_check(says("That code did not match.") && strlen(after_wrong) == 6 && strcmp(after_wrong, renewed_code),
             "`wrong` draws another new code");
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL, "nothing was kept");
}

/* A verified answer: the login and pairing key are kept, the guest session ends and the panel dials as itself. */
static void adopted(void)
{
    fake_join_mac_matches(true);
    fake_mqtt_deliver(DOWN, "{\"v\":1}");
    hp_eq_str(fake_mqtt_published(UP, NULL, NULL), "{\"ok\":false}", "a payload with no MAC is refused");
    fake_mqtt_deliver(DOWN, ANSWER);
    hp_eq_str(fake_mqtt_published(UP, NULL, NULL), "{\"ok\":true}", "a verified answer is acknowledged");
    bool secret = false;
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "mqtt://192.168.1.20:1884", "the server's broker is kept");
    hp_eq_str(fake_keep_peek("mqtt-link", "id", NULL), "panel_a", "with the login it sent");
    hp_check(fake_keep_peek("mqtt-link", "pass", &secret) && secret, "and the password as a secret");
    hp_eq_str(fake_keep_peek("mqtt-link", "server", NULL), "a1b2", "and the server's id, which alone may move it");
    hp_check(fake_keep_peek("mqtt-link", "pair", &secret) && secret, "and the pairing key as a secret");
    ticks(1);
    hp_check(status() && says("now belongs to Home"), "the glass says whose panel it is now");
    ticks(8);
    hp_eq_str(fake_mqtt_last_uri(), "mqtt://192.168.1.20:1884", "the panel dials the kept broker");
    hp_eq_str(fake_mqtt_last_username(), "panel_a", "as itself");
    hp_eq_int(fake_mqtt_live_clients(), 1, "the guest session is gone");
}

/* Left after the join, the panel has a server: no join, no browse, until Forget server. */
static void closed(void)
{
    hp_check(cap_mqtt_join_step("skip", NULL), "the screen is left");
    hp_check(!status(), "once the screen is left there is no join");
    hp_check(!cap_mqtt_join_step("look", NULL) && !cap_mqtt_join_step("pick.0", NULL) &&
             !cap_mqtt_join_step("type", "192.168.1.9"), "and a panel with a server opens none");
    int browses = fake_join_browses();
    ticks(4);
    hp_eq_int(fake_join_browses(), browses, "nor browses again");

    hp_check(cap_mqtt_forgettable(), "a server a LAN join kept may be forgotten");
    hp_check(cap_mqtt_forget(), "Forget server erases what was kept");
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL && fake_keep_peek("mqtt-link", "pass", NULL) == NULL &&
             fake_keep_peek("mqtt-link", "server", NULL) == NULL && fake_keep_peek("mqtt-link", "pair", NULL) == NULL,
             "uri, password, server id and pairing key");
    hp_check(!cap_mqtt_forgettable(), "and then there is nothing left to forget");
    fresh_boot();
    hp_check(cap_mqtt_join_open() && status() && says("\"go\":\"Type the address\""),
             "after the restart the panel joins as a new one");
}

int main(void)
{
    nothing_found();
    browse();
    pick();
    one_proof_per_code();
    adopted();
    closed();
    return hp_done("mqtt-link joins a server on its LAN by the code on its glass (plugin)");
}
