/* @req PROV-2 @req SEC-36 @req SEC-37 @req SEC-40 @req UI-212
 * A panel with no server: one code for every server found, the login of the one that proves it, and what the screen says
 * for each way that can end. The arithmetic is fake_join.c's.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
/* host-def: -UMQTT_LINK_URI */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hex_text.h"
#include "hostplug.h"
#include "mbedtls/ssl.h"
#include "mqtt_client.h"
#include "plug.h"

#define DOWN "disp/" FAKE_IDENT_ID "/dn/adopt"
#define UP "disp/" FAKE_IDENT_ID "/up/adopt"
#define ANNOUNCE "disp/" FAKE_IDENT_ID "/up/announce"
#define SPELLED "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"   /* fake_join.c's matching tag */
#define HOME "ws://192.168.1.20:8123/api/lumilang/mqtt"
#define VAULT "wss://192.168.1.40:8123/api/lumilang/mqtt"
#define PIN "pin:" SPELLED
#define CABIN "ws://192.168.1.30:8123/api/lumilang/mqtt"
#define BEGIN(id) "2.00112233445566778899aabbccddeeff." SPELLED "." id
#define KEPT "ws://192.168.1.20:8124/api/lumilang/mqtt"
#define BODY(uri, more) "{\"v\":2,\"server\":\"a1b2\",\"uri\":\"" uri "\",\"login\":\"panel_a\",\"password\":\"pw\"" more "}"

static cap_mqtt_join_t s_join;
static int s_changes;

static void count_change(void)
{
    s_changes++;
}

static void ticks(int count)
{
    for (int index = 0; index < count; index++) {
        hp_advance_ms(250);
        hp_tick();
        hp_pump();
    }
}

static void at(cap_mqtt_join_phase_t phase, const char *what)
{
    hp_check(cap_mqtt_join_read(&s_join), "%s", what);
    hp_eq_int(s_join.phase, phase, what);
}

/* A panel with no server kept, booted afresh: the last case's link goes before its fakes are reset. */
static void fresh_boot(void)
{
    const plug_entry_t *running = plug_find("mqtt-link");
    if (running) {
        plug_stop(running);
    }
    hp_pump();   /* the worker ends the last case's clients */
    fake_reset_all();
    fake_join_reset();
    fake_tcp_set_up(ESP_OK);
    fake_ident_provision();
    hp_boot();
    cap_mqtt_join_watch(count_change);
    ticks(2);
}

/* Home, and Cabin when `count` is 2, found and in touch: the code is up. */
static void code_up(int count)
{
    fresh_boot();
    fake_join_answer("a1b2", "Home", HOME);
    if (count > 1) {
        fake_join_answer("c3d4", "Cabin", CABIN);
    }
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    fake_mqtt_speak_as(HOME);
    fake_mqtt_connect();
    if (count > 1) {
        fake_mqtt_speak_as(CABIN);
        fake_mqtt_connect();
        fake_mqtt_speak_as(HOME);
    }
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "the code is up");
}

/* One code typed at the server spoken as: its begin, then a login whose tag holds or not. */
static void login_at(const char *begin, bool right, const char *body)
{
    fake_join_mac_matches(right);
    fake_mqtt_deliver(DOWN, begin);
    ticks(2);
    char login[1024] = SPELLED ".";
    hex_encode((const uint8_t *) body, strlen(body), login + 65);
    fake_mqtt_deliver(DOWN, login);
    ticks(2);
}

static void typed_at(const char *begin, bool right)
{
    login_at(begin, right, BODY(KEPT, ""));
}

/* mDNS blocked or another subnet: the screen says so and keeps looking, and a typed address takes a found one's path. */
static void nothing_found(void)
{
    fresh_boot();
    hp_check(cap_mqtt_join_open(), "no server kept: the join is open");
    hp_check(!cap_mqtt_join_asked(), "nobody asked for the setup screen yet");
    hp_check(cap_mqtt_join_ask() && cap_mqtt_join_asked() && !cap_mqtt_join_asked(),
             "a screen's Pair reaches the core once");   /* @req WEB-16 */
    hp_eq_int(fake_mqtt_init_calls(), 0, "and the panel dials nothing before its screen looks");
    hp_check(cap_mqtt_join_step("look", NULL) && !cap_mqtt_join_step("look", NULL), "the setup screen asks for a browse, once");
    at(CAP_MQTT_JOIN_LOOKING, "it looks");
    ticks(4);
    at(CAP_MQTT_JOIN_NOTHING, "nothing found is said");
    hp_check(cap_mqtt_join_step("hand", NULL), "the address field opens");
    at(CAP_MQTT_JOIN_TYPING, "for typing");
    hp_check(!cap_mqtt_join_step("type", "a b"), "what is no address is refused");
    at(CAP_MQTT_JOIN_MISTYPED, "and said so");
    hp_check(cap_mqtt_join_step("back", NULL), "Back closes the field");
    at(CAP_MQTT_JOIN_NOTHING, "and shows what was there");
    hp_check(!cap_mqtt_join_step("type", "192.168.1.21"), "a closed field takes nothing");
    cap_mqtt_join_step("hand", NULL);
    hp_check(cap_mqtt_join_step("type", "192.168.1.21"), "a typed address is taken");
    ticks(2);
    at(CAP_MQTT_JOIN_CONNECTING, "and the panel connects");
    hp_eq_str(fake_mqtt_last_uri(), "ws://192.168.1.21:8123/api/lumilang/mqtt", "to that host's one door");
    hp_eq_str(fake_mqtt_last_username(), "guest", "as guest");
    fake_mqtt_disconnect();
    ticks(1);
    at(CAP_MQTT_JOIN_UNREACHABLE, "a server that does not answer is said so");
    cap_mqtt_join_step("hand", NULL);
    hp_check(cap_mqtt_join_step("type", "192.168.1.22"), "and another address may be typed");
    ticks(2);
    hp_eq_str(fake_mqtt_last_uri(), "ws://192.168.1.22:8123/api/lumilang/mqtt", "which is dialed too");
    fake_mqtt_disconnect();
    fake_join_answer("a1b2", "Home", HOME);
    ticks(44);
    hp_eq_str(fake_mqtt_last_uri(), HOME, "a server that answers late is dialed as well");
    hp_check(cap_mqtt_join_step("skip", NULL), "Not now");
    ticks(1);
    hp_eq_int(fake_mqtt_live_clients(), 0, "ends every guest session");
    hp_check(cap_mqtt_join_step("look", NULL), "and the join can start again");
}

/* A server whose record has no `pair=2` is never offered the code, and an earlier exchange is never tried. */
static void outdated(void)
{
    fresh_boot();
    fake_join_answer_outdated("a1b2", "Home", HOME);
    cap_mqtt_join_step("look", NULL);
    ticks(6);
    at(CAP_MQTT_JOIN_OUTDATED, "a server too old for the panel is said so");
    hp_eq_str(s_join.server, "Home", "by name");
    hp_eq_int(fake_mqtt_init_calls(), 0, "and not dialed");
}

/* Two servers get one code and one nonce; the guest is only a guest, and the code is in no message. */
static void one_code_for_all(void)
{
    int heard = s_changes;
    code_up(2);
    hp_check(s_changes > heard, "the screen heard each step");
    hp_eq_int(fake_join_browses(), 1, "one browse ran");
    hp_eq_int(fake_mqtt_live_clients(), 2, "both servers found are in touch");
    hp_eq_str(fake_mqtt_last_username(), "guest", "as guest");
    hp_check(!fake_mqtt_last_had_password(), "with no password");
    hp_eq_str(fake_mqtt_last_client_id(), FAKE_IDENT_ID, "under the panel's own id");
    hp_check(!fake_mqtt_will_topic()[0], "and no will a guest may not publish");
    hp_eq_str(fake_mqtt_last_subscribe_topic(), DOWN, "listening on dn/adopt");
    hp_eq_int(fake_mqtt_subscribe_count(), 2, "alone, at each server");
    const char *home = fake_mqtt_published_to(HOME, ANNOUNCE), *cabin = fake_mqtt_published_to(CABIN, ANNOUNCE);
    hp_check(home && cabin && !strcmp(home, cabin), "both get the same announce");
    hp_check(home && !strncmp(home, "{\"nonce\":\"", 10) && strspn(home + 10, "0123456789abcdef") == 32 &&
             !strncmp(home + 42, "\",\"pair\":2,\"tls\":false,\"", 24), "a 32-digit nonce, and the exchange the panel speaks");
    int retain = -1;
    fake_mqtt_published(ANNOUNCE, NULL, &retain);
    hp_eq_int(retain, 0, "not retained");
    hp_eq_int((long) strlen(s_join.code), 6, "six digits");
    hp_check(home && strstr(home, "\"account\":\"guest\"") && !strstr(home, s_join.code), "the announce does not carry them");
    ticks(60);
    hp_eq_int(fake_join_browses(), 1, "with the code up it looks only now and then");
}

/* A wrong code stays on the glass twice; the third, at whichever server, draws a new one that both hear of. */
static void three_tries(void)
{
    code_up(2);
    char code[7], nonce[33];
    strcpy(code, s_join.code);
    snprintf(nonce, sizeof nonce, "%.32s", fake_mqtt_published_to(HOME, ANNOUNCE) + 10);
    fake_mqtt_deliver_retained(DOWN, BEGIN("a1b2"));
    ticks(2);
    hp_check(fake_mqtt_published(UP, NULL, NULL) == NULL, "a retained dn/adopt is no answer");
    fake_mqtt_deliver(DOWN, "wrong");
    fake_mqtt_deliver(DOWN, BEGIN("c3d4"));
    ticks(4);
    hp_check(fake_mqtt_published(UP, NULL, NULL) == NULL, "nor is another exchange's word, or another server's name");
    typed_at(BEGIN("a1b2"), false);
    hp_eq_str(fake_mqtt_published_to(HOME, UP), "{\"ok\":false}", "a wrong code is told to the server");
    at(CAP_MQTT_JOIN_WRONG_CODE, "and to the person");
    hp_eq_str(s_join.code, code, "the code stands");
    fake_mqtt_speak_as(CABIN);
    typed_at(BEGIN("c3d4"), false);
    at(CAP_MQTT_JOIN_WRONG_CODE, "a second one, at the other server");
    fake_mqtt_speak_as(HOME);
    typed_at(BEGIN("a1b2"), false);
    at(CAP_MQTT_JOIN_NEW_CODE, "the third draws a new code");
    hp_check(strcmp(s_join.code, code) && strlen(s_join.code) == 6, "of six digits");
    const char *home = fake_mqtt_published_to(HOME, ANNOUNCE), *cabin = fake_mqtt_published_to(CABIN, ANNOUNCE);
    hp_check(home && cabin && !strcmp(home, cabin) && strncmp(home + 10, nonce, 32), "and both servers hear its new nonce");
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL, "nothing was kept");
}

/* A server that takes the last try and leaves holds up nobody: ten seconds on, there is a new code. */
static void last_try_left(void)
{
    code_up(1);
    char code[7];
    strcpy(code, s_join.code);
    for (int index = 0; index < 3; index++) {
        fake_mqtt_deliver(DOWN, BEGIN("a1b2"));
        ticks(2);
        const char *share = fake_mqtt_published(UP, NULL, NULL);
        hp_check(share && !strncmp(share, "{\"y\":\"", 6) && strlen(share) == 72, "each begin gets a share");
    }
    at(CAP_MQTT_JOIN_CODE, "no code was wrong yet");
    ticks(42);
    at(CAP_MQTT_JOIN_NEW_CODE, "the tries are gone, so the code goes");
    hp_check(strcmp(s_join.code, code), "for another");
}

/* The server goes with the code up and comes back: the same code, announced again. */
static void lost_and_back(void)
{
    code_up(1);
    char code[7], announced[1024];
    strcpy(code, s_join.code);
    snprintf(announced, sizeof announced, "%s", fake_mqtt_published(ANNOUNCE, NULL, NULL));
    int published = fake_mqtt_publish_count();
    fake_mqtt_disconnect();
    ticks(1);
    at(CAP_MQTT_JOIN_LOST, "a server gone with the code up is said so");
    hp_eq_str(s_join.code, "", "and no code is asked for meanwhile");
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "back again");
    hp_eq_str(s_join.code, code, "the same code stands");
    hp_check(fake_mqtt_publish_count() == published + 1 && !strcmp(fake_mqtt_published(ANNOUNCE, NULL, NULL), announced), "announced anew");
}

static void expired(void)
{
    code_up(1);
    ticks(4 * 601);
    at(CAP_MQTT_JOIN_EXPIRED, "after ten minutes the code has expired");
    hp_eq_int(fake_mqtt_live_clients(), 0, "and no server is in touch");
    hp_check(cap_mqtt_join_step("again", NULL), "New code");
    ticks(2);
    hp_check(fake_mqtt_speak_as(HOME), "dials the server again");
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "with a code");
}

static void refused(void)
{
    code_up(1);
    fake_mqtt_refuse(5);
    ticks(2);
    hp_eq_int(fake_mqtt_live_clients(), 0, "a server that refuses the guest is not asked again and again");
    at(CAP_MQTT_JOIN_REFUSED, "and the screen says that the panel was not added");
}

#define DESIGN "disp/" FAKE_IDENT_ID "/dn/lumilang/doc"

static void ignore_piece(const char *leaf, const char *piece, size_t length, size_t offset, size_t total)
{
    (void) leaf; (void) piece; (void) length; (void) offset; (void) total;
}

/* A verified login: it and the pairing key are kept, the server hears so, and the panel dials as itself. */
static void adopted(void)
{
    code_up(2);
    typed_at(BEGIN("a1b2"), true);
    hp_eq_str(fake_mqtt_published_to(HOME, UP), "{\"ok\":\"" SPELLED "\"}", "the panel's tag tells the server");
    ticks(1);
    at(CAP_MQTT_JOIN_JOINED, "the glass says it is paired");
    bool secret = false;
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), KEPT, "the server's broker is kept");
    hp_eq_str(fake_keep_peek("mqtt-link", "id", NULL), "panel_a", "with the login it sent");
    hp_check(fake_keep_peek("mqtt-link", "pass", &secret) && secret, "and the password as a secret");
    hp_eq_str(fake_keep_peek("mqtt-link", "server", NULL), "a1b2", "and the server's id, which alone may move it");
    hp_check(fake_keep_peek("mqtt-link", "pair", &secret) && secret, "and the pairing key as a secret");
    ticks(8);
    hp_eq_str(fake_mqtt_last_uri(), KEPT, "the panel dials the kept broker");
    hp_eq_str(fake_mqtt_last_username(), "panel_a", "as itself");
    hp_eq_int(fake_mqtt_live_clients(), 1, "every guest session is gone");
    cap_mqtt_subscribe_pieces("lumilang/doc", SIZE_MAX, ignore_piece);
    at(CAP_MQTT_JOIN_JOINED, "paired, and");
    hp_check(!s_join.design, "no design has come yet");
    fake_mqtt_deliver_retained(DESIGN, "");
    ticks(1);
    at(CAP_MQTT_JOIN_JOINED, "a cleared design is no design");
    hp_check(!s_join.design, "so the paired screen stays its time");
    fake_mqtt_deliver_retained(DESIGN, "{\"id\":\"first\"}");
    ticks(1);
    at(CAP_MQTT_JOIN_JOINED, "the server's first design arrives");
    hp_check(s_join.design, "and the screen may go on at once");
}

/* Typing `address` into the empty screen, then that server's code: the panel in touch with the one it typed. */
static void address_typed(const char *address)
{
    fresh_boot();
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    cap_mqtt_join_step("hand", NULL);
    hp_check(cap_mqtt_join_step("type", address), "%s is taken", address);
    ticks(2);
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "and its server gets the code");
}

/* A typed server is dialed where it was typed, whatever address it names itself, and is never looked for. */
static void typed_server(void)
{
    address_typed("ha.lan");
    typed_at(BEGIN("a1b2"), true);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "ws://ha.lan:8123/api/lumilang/mqtt", "the typed address is kept");
    hp_check(fake_keep_peek("mqtt-link", "pair", NULL) == NULL, "without a pairing key, so nothing seeks it");
    ticks(8);
    hp_check(cap_mqtt_forgettable(), "and Settings can forget it");
    address_typed("ha.lan");
    login_at(BEGIN("a1b2"), true, BODY(VAULT, ",\"tls\":\"" PIN "\""));
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), VAULT, "HTTPS picked in Home Assistant takes the place of a typed plain address");
    hp_eq_str(fake_keep_peek("mqtt-link", "cn", NULL), PIN, "with its certificate");
}

/* Over HTTPS: the guest takes any certificate, the panel only the one its pairing named, and never plain HTTP after it. */
static void over_https(void)
{
    mbedtls_ssl_config conf;
    unsigned char served[32], other[32] = {0};
    for (size_t index = 0; index < sizeof served; index++) {
        served[index] = (unsigned char) (0x01 + 0x22 * (index % 8));   /* SPELLED, as its bytes */
    }
    mbedtls_x509_crt right = {.raw = {.p = served, .len = 32}}, wrong = {.raw = {.p = other, .len = 32}};
    uint32_t flags = MBEDTLS_X509_BADCERT_NOT_TRUSTED;
    address_typed("https://192.168.1.40:8123");
    hp_check(strstr(fake_mqtt_published(ANNOUNCE, NULL, NULL), "\"tls\":true ,\""), "the server hears that the panel came over HTTPS");
    hp_check(fake_mqtt_tls_conf(&conf) == ESP_OK && conf.verify, "the guest's connection has its own check");
    hp_check(!conf.verify(NULL, &wrong, 0, &flags) && !flags, "which takes any certificate: the code proves the server");
    typed_at(BEGIN("a1b2"), true);
    at(CAP_MQTT_JOIN_REFUSED, "a plain address after HTTPS is no login");
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL, "and nothing is kept");
    address_typed("https://192.168.1.40:8123");
    login_at(BEGIN("a1b2"), true, BODY(VAULT, ",\"tls\":\"" PIN "\""));
    ticks(8);
    hp_eq_str(fake_mqtt_last_uri(), VAULT, "the panel dials its server over HTTPS");
    hp_check(fake_mqtt_tls_conf(&conf) == ESP_OK && conf.verify, "with a check of its own");
    flags = MBEDTLS_X509_BADCERT_NOT_TRUSTED;
    hp_check(!conf.verify(NULL, &wrong, 1, &flags) && !flags, "who signed the pinned certificate does not count");
    hp_check(!conf.verify(NULL, &right, 0, &flags) && !flags, "the pinned certificate passes");
    fake_mqtt_connect();
    hp_check(!conf.verify(NULL, &wrong, 0, &flags) && flags, "another one does not");
    fake_mqtt_transport_error();
    const char *why = NULL;
    hp_eq_int(cap_mqtt_state(&why), CAP_MQTT_REFUSED, "the panel says so");
    hp_check(why && strstr(why, "certificate has changed"), "and why");
    hp_eq_str(fake_mqtt_last_username(), "panel_a", "and asks nobody else");
    address_typed("https://home.example.org");
    login_at(BEGIN("a1b2"), true, BODY("wss://home.example.org:443/api/lumilang/mqtt", ",\"tls\":\"name:home.example.org\""));
    ticks(8);
    hp_eq_str(fake_mqtt_last_common_name(), "home.example.org", "a public certificate is checked by its name");
    hp_check(fake_mqtt_tls_conf(&conf) == ESP_OK && !conf.verify, "against the authorities the panel knows");
    hp_eq_int(fake_mqtt_last_reconnect_ms(), 20000, "a removed panel asks too seldom to be shut out");
    fake_mqtt_handshake_error(-MBEDTLS_ERR_X509_FATAL_ERROR);
    why = NULL;
    hp_eq_int(cap_mqtt_state(&why), CAP_MQTT_REFUSED, "a certificate no authority signed is refused");
    hp_check(why && strstr(why, "certificate is not valid"), "and said");
}

/* Nine exchanges a server: past them it is answered nothing, and the code stays for the others. */
static void nine_tries_each(void)
{
    code_up(2);
    for (int code = 0; code < 3; code++) {
        for (int index = 0; index < 3; index++) {
            typed_at(BEGIN("a1b2"), false);
        }
    }
    at(CAP_MQTT_JOIN_NEW_CODE, "three codes were drawn");
    char code[7];
    strcpy(code, s_join.code);
    int published = fake_mqtt_publish_count();
    for (int index = 0; index < 3; index++) {
        typed_at(BEGIN("a1b2"), true);
    }
    hp_eq_int(fake_mqtt_publish_count(), published, "a tenth try is answered nothing, not even with the right code");
    at(CAP_MQTT_JOIN_NEW_CODE, "and changes nothing");
    hp_eq_str(s_join.code, code, "the code stands");
    fake_mqtt_speak_as(CABIN);
    typed_at(BEGIN("c3d4"), false);
    at(CAP_MQTT_JOIN_WRONG_CODE, "the other server still has its tries");
}

/* A home server that was restarting, or stood behind a neighbour's, still gets the code that is up. */
static void late_server(void)
{
    code_up(1);
    char code[7];
    strcpy(code, s_join.code);
    fake_join_answer("c3d4", "Cabin", CABIN);
    ticks(4 * 32);
    hp_check(fake_mqtt_speak_as(CABIN), "a server that answers once the code is up is dialed");
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "and the code is up still");
    hp_eq_str(s_join.code, code, "the same one");
    hp_check(fake_mqtt_published_to(CABIN, ANNOUNCE) != NULL, "for that server too");
}

/* One server at two addresses: the second is dialed only once the first does not answer. */
static void two_addresses(void)
{
    fresh_boot();
    fake_join_answer("a1b2", "Home", HOME);
    fake_join_answer("a1b2", "Home", CABIN);
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    fake_mqtt_connect();
    ticks(4);
    hp_eq_int(fake_mqtt_init_calls(), 1, "one server gets one session, whatever addresses it has");
    fake_mqtt_disconnect();
    ticks(4 * 15);
    hp_eq_str(fake_mqtt_last_uri(), HOME, "a short loss of touch keeps it");
    at(CAP_MQTT_JOIN_LOST, "and says so");
    ticks(4 * 5);
    hp_eq_str(fake_mqtt_last_uri(), CABIN, "its other address follows once the first stays silent");
    hp_eq_int(fake_mqtt_live_clients(), 1, "in its place");
    at(CAP_MQTT_JOIN_LOST, "with the code still to come back");
    fake_mqtt_disconnect();
    ticks(3);
    hp_eq_str(fake_mqtt_last_uri(), HOME, "and the first one has its turn again");
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "so the code is back");
}

/* Home Assistant updated while the panel's screen says it is too old. */
static void updated(void)
{
    outdated();
    fake_join_reset();
    fake_join_answer("a1b2", "Home", HOME);
    ticks(4 * 12);
    hp_eq_str(fake_mqtt_last_uri(), HOME, "an updated server is dialed without a tap");
}

/* Four that turn the guest away, and a fifth: it waits for a session and gets it. */
static void more_than_sessions(void)
{
    static const char *const URIS[] = {"ws://192.168.1.31:8123/a", "ws://192.168.1.32:8123/a", "ws://192.168.1.33:8123/a", "ws://192.168.1.34:8123/a"};
    static const char *const IDS[] = {"e1", "e2", "e3", "e4"};
    fresh_boot();
    for (size_t index = 0; index < 4; index++) {
        fake_join_answer(IDS[index], "Other", URIS[index]);
    }
    fake_join_answer("a1b2", "Home", HOME);
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    hp_eq_int(fake_mqtt_live_clients(), 4, "four at a time");
    fake_mqtt_speak_as(URIS[0]);
    fake_mqtt_refuse(5);
    ticks(3);
    hp_eq_str(fake_mqtt_last_uri(), HOME, "the fifth is dialed once one turns the panel away");
    fresh_boot();
    for (size_t index = 0; index < 4; index++) {
        fake_join_answer_secure(IDS[index], "Other", index % 2 ? "wss://192.168.1.43:8123/a" : "wss://192.168.1.41:8123/a", "");
    }
    fake_join_answer_secure("e9", "Other", "wss://192.168.1.42:8123/a", "");
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    hp_eq_int(fake_mqtt_live_clients(), 2, "and no more than two over HTTPS, for each holds internal RAM");
}

/* A server that trickles its answer is dialed no longer than twenty seconds; one that is only full is dialed on. */
static void slow_and_full(void)
{
    fresh_boot();
    fake_join_answer("a1b2", "Home", HOME);
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    hp_eq_int(fake_mqtt_live_clients(), 1, "it is dialed");
    ticks(4 * 21);
    hp_eq_int(fake_mqtt_live_clients(), 0, "and given up");
    at(CAP_MQTT_JOIN_UNREACHABLE, "which the screen says");
    code_up(1);
    fake_mqtt_disconnect();
    fake_mqtt_refuse(3);
    ticks(4);
    hp_eq_int(fake_mqtt_live_clients(), 1, "a server that has no room yet is asked again");
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "and the code comes back");
    fake_mqtt_refuse(5);
    ticks(2);
    at(CAP_MQTT_JOIN_REFUSED, "one that turns the panel away is said so, not that the code comes back");
}

/* A server that still holds the panel's last session refuses the guest until that ends: the panel is still trying. */
static void held_by_the_last_session(void)
{
    fresh_boot();
    fake_join_answer("a1b2", "Home", HOME);
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    fake_mqtt_refuse(3);
    fake_mqtt_disconnect();
    ticks(4 * 30);
    at(CAP_MQTT_JOIN_CONNECTING, "a refusal that ends by itself is not said as one that needs a new start");
    fake_mqtt_transport_error();
    fake_mqtt_disconnect();
    ticks(1);
    at(CAP_MQTT_JOIN_UNREACHABLE, "and a server gone since is said so");
    fake_mqtt_refuse(3);
    ticks(1);
    at(CAP_MQTT_JOIN_CONNECTING, "back, and still busy");
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "the code is up at once when the server takes the panel");
}

static void busy_for_ever(void)
{
    fresh_boot();
    fake_join_answer("a1b2", "Home", HOME);
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    fake_mqtt_refuse(3);
    ticks(4 * 100);
    fake_mqtt_refuse(3);
    ticks(1);
    at(CAP_MQTT_JOIN_CONNECTING, "a lost session is waited out");
    ticks(4 * 15);
    fake_mqtt_refuse(3);
    ticks(1);
    at(CAP_MQTT_JOIN_UNREACHABLE, "then the screen says that the server does not answer");
    fake_mqtt_refuse(3);
    ticks(4);
    at(CAP_MQTT_JOIN_UNREACHABLE, "and does not go back to connecting");
    hp_eq_int(fake_mqtt_live_clients(), 1, "while the panel dials on");
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "so the code still comes");
}

/* Only the server that gave the login can end the wait for its word, and no login is kept that it cannot be told of. */
static void last_word(void)
{
    code_up(2);
    fake_mqtt_link_drops(true);
    typed_at(BEGIN("a1b2"), true);
    fake_mqtt_speak_as(CABIN);
    fake_mqtt_acknowledge(1);
    ticks(4);
    at(CAP_MQTT_JOIN_CONNECTING, "another server's word does not end the wait");
    ticks(4 * 8);
    at(CAP_MQTT_JOIN_REFUSED, "a server that never had the panel's word is said so");
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL && fake_keep_peek("mqtt-link", "pass", NULL) == NULL,
             "and the login it has dropped is dropped here too");
    hp_check(cap_mqtt_join_step("again", NULL), "Try again");
    ticks(4);
    hp_check(fake_mqtt_speak_as(HOME), "dials it anew");
    code_up(1);
    fake_join_mac_matches(true);
    fake_mqtt_deliver(DOWN, BEGIN("a1b2"));
    ticks(2);
    char login[1024] = SPELLED ".";
    hex_encode((const uint8_t *) BODY(KEPT, ""), strlen(BODY(KEPT, "")), login + 65);
    fake_mqtt_deliver(DOWN, login);
    fake_mqtt_disconnect();
    ticks(3);
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL, "a login from a server that left is not kept");
    at(CAP_MQTT_JOIN_LOST, "and the code stands until it is back");
}

#define TYPED "mqtt://192.168.1.20:1883"

/* Pairing over a server the person typed, cut short at each write in turn: that address never stays without its mark. @req SEC-72 */
static void cut_short(void)
{
    int whole = 0, none = 0;
    for (size_t spare = 0; spare <= 600; spare += 24) {
        code_up(2);
        fake_keep_seed("mqtt-link", "uri", TYPED);
        fake_keep_seed("mqtt-link", "own", TYPED);
        fake_keep_fill("mqtt-link", spare);
        typed_at(BEGIN("a1b2"), true);
        ticks(1);
        const char *uri = fake_keep_peek("mqtt-link", "uri", NULL), *own = fake_keep_peek("mqtt-link", "own", NULL);
        hp_check(!uri || !strcmp(uri, KEPT) || (own && !strcmp(own, uri)), "with %u bytes free", (unsigned) spare);
        whole += uri && !strcmp(uri, KEPT);
        none += !uri;
    }
    hp_check(whole && none, "the cuts reach from the first write to past the last (%d whole, %d with no server)", whole, none);
}

/* A server that floods its topic takes no other server's turn. */
static void flooded(void)
{
    code_up(2);
    fake_mqtt_speak_as(HOME);
    fake_mqtt_deliver(DOWN, "2.");
    fake_mqtt_speak_as(CABIN);
    fake_mqtt_deliver(DOWN, BEGIN("c3d4"));
    for (int index = 0; index < 4; index++) {
        fake_mqtt_speak_as(HOME);
        fake_mqtt_deliver(DOWN, "2.");
        ticks(1);
    }
    hp_check(fake_mqtt_published_to(CABIN, UP) != NULL, "the other one is answered");
}

/* The UI never waits for a client that is still dialing: the worker ends it. */
static void closed_elsewhere(void)
{
    code_up(2);
    cap_mqtt_join_step("skip", NULL);
    hp_eq_int(fake_mqtt_live_clients(), 2, "leaving the screen waits for no client");
    ticks(1);
    hp_eq_int(fake_mqtt_live_clients(), 0, "and the worker ends both");
}

/* A browse that found no heap is over all the same. */
static void browse_lost(void)
{
    fresh_boot();
    fake_join_browse_takes(40000);
    cap_mqtt_join_step("look", NULL);
    ticks(4 * 16);
    at(CAP_MQTT_JOIN_NOTHING, "a browse without a result ends");
    fake_join_browse_takes(0);
    fake_join_answer("a1b2", "Home", HOME);
    ticks(4 * 40);
    hp_eq_str(fake_mqtt_last_uri(), HOME, "and the next one finds the server");
}

static void without_wifi(void)
{
    code_up(1);
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    fake_mqtt_disconnect();
    ticks(1);
    at(CAP_MQTT_JOIN_NO_NETWORK, "a lost Wi-Fi is said so");
    fake_tcp_set_up(ESP_OK);
    fake_mqtt_connect();
    ticks(1);
    at(CAP_MQTT_JOIN_CODE, "and the code is back with it");
}

/* Left after the join, the panel has a server: no join, no browse, until Forget server. */
static void closed(void)
{
    hp_check(cap_mqtt_join_step("skip", NULL), "the screen is left");
    hp_check(!cap_mqtt_join_read(&s_join), "once the screen is left there is no join");
    hp_check(!cap_mqtt_join_ask() && !cap_mqtt_join_asked(), "and a Pair asks for no setup screen");
    hp_check(!cap_mqtt_join_step("look", NULL) && !cap_mqtt_join_step("hand", NULL) &&
             !cap_mqtt_join_step("type", "192.168.1.9"), "and a panel with a server opens none");
    int browses = fake_join_browses();
    ticks(4);
    hp_eq_int(fake_join_browses(), browses, "nor browses again");
    hp_check(cap_mqtt_forgettable(), "a server a LAN join kept may be forgotten");
    fake_mqtt_connect();
    hp_eq_int(fake_mqtt_live_clients(), 1, "the panel is signed in");
    hp_check(cap_mqtt_forget(), "Forget server erases what was kept");
    hp_eq_int(fake_mqtt_live_clients(), 0, "and says goodbye, or the server would refuse the guest until the old session ends");
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL && fake_keep_peek("mqtt-link", "pass", NULL) == NULL &&
             fake_keep_peek("mqtt-link", "server", NULL) == NULL && fake_keep_peek("mqtt-link", "pair", NULL) == NULL,
             "uri, password, server id and pairing key");
    hp_check(!cap_mqtt_forgettable(), "and then there is nothing left to forget");
    fresh_boot();
    hp_check(cap_mqtt_join_open(), "after the restart the panel joins as a new one");
}

/* Done tapped while the panel's last word is on its way: the word still goes out, and the panel still dials as itself. */
static void left_at_once(void)
{
    code_up(1);
    fake_mqtt_link_drops(true);
    typed_at(BEGIN("a1b2"), true);
    hp_check(cap_mqtt_join_step("skip", NULL), "the screen is left while the server has not answered");
    ticks(4 * 9);
    hp_check(fake_keep_peek("mqtt-link", "uri", NULL) == NULL, "no login is left behind");
    hp_check(cap_mqtt_join_step("look", NULL), "and the setup screen can look again");
    code_up(1);
    typed_at(BEGIN("a1b2"), true);
    hp_check(cap_mqtt_join_step("skip", NULL), "the screen is left at once");
    ticks(8);
    hp_eq_str(fake_mqtt_last_username(), "panel_a", "the panel still dials as itself");
    hp_check(!cap_mqtt_join_read(&s_join), "and nothing of the join is left");
}

/* The server's first screen covers the paired one, so nobody closes that: the panel still finds a server that moved. */
static void never_left(void)
{
    code_up(1);
    typed_at(BEGIN("a1b2"), true);
    ticks(8);
    int browsed = fake_join_browses();
    fake_mqtt_connect();
    fake_mqtt_disconnect();
    ticks(4 * 130);
    hp_eq_int(fake_join_browses(), browsed + 1, "and with nobody closing the paired screen a moved server is still looked for");
}

/* After Forget on an install-link panel, with Home Assistant on another network (nothing found by browsing): the address typed as a
 * web address pairs again, over TLS on its own port. @req SEC-40 */
static void another_network_after_forget(void)
{
    fresh_boot();
    cap_mqtt_join_ask();
    cap_mqtt_join_step("look", NULL);
    ticks(4);
    at(CAP_MQTT_JOIN_NOTHING, "nothing found on this network");
    cap_mqtt_join_step("hand", NULL);
    hp_check(cap_mqtt_join_step("type", "https://ha.example.org"), "a name typed as a web address is taken");
    ticks(2);
    hp_check(fake_mqtt_speak_as("wss://ha.example.org:443/api/lumilang/mqtt"), "and dialed over TLS on its own port, as an install link does");
}

int main(void)
{
    nothing_found();
    another_network_after_forget();
    outdated();
    one_code_for_all();
    three_tries();
    last_try_left();
    lost_and_back();
    expired();
    refused();
    adopted();
    closed();
    left_at_once();
    never_left();
    typed_server();
    over_https();
    late_server();
    two_addresses();
    updated();
    more_than_sessions();
    slow_and_full();
    held_by_the_last_session();
    busy_for_ever();
    last_word();
    cut_short();
    closed_elsewhere();
    flooded();
    browse_lost();
    nine_tries_each();
    without_wifi();
    return hp_done("mqtt-link joins a server on its LAN by one code for all (plugin)");
}
