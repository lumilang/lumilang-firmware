/* @req PROV-2 @req SEC-36 @req SEC-40
 * A panel whose LAN server stopped answering looks for that server's id, and dials its new address with its login only
 * once the server there proved the pairing key for that address within 5 s; a refused or late answer keeps the old one,
 * and a panel whose broker came from its setup page never looks. One kept over HTTPS stays there, with its certificate.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
/* host-def: -UMQTT_LINK_URI */
#include "mbedtls/x509_crt.h"
#include <stdio.h>
#include <string.h>

#include "cap_mqtt.h"
#include "esp_timer.h"
#include "fakes.h"
#include "hostplug.h"
#include "plug.h"

#define DOWN "disp/" FAKE_IDENT_ID "/dn/verify"
#define PROVED "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"   /* fake_join.c's matching MAC */

static int64_t s_lost_us;   /* when the broker went away */

/* Ticks until `after` seconds past the loss, on the fake clock: a tick may move it more than its own step. */
static void until(int after)
{
    while (esp_timer_get_time() < s_lost_us + after * 1000000LL) {
        hp_advance_ms(250);
        hp_tick();
        hp_pump();
    }
}

/* A panel that joined Home at .20, Home now at .21 beside another server; `server` empty for a typed broker line. */
static void boot(const char *server)
{
    const plug_entry_t *running = plug_find("mqtt-link");
    if (running) {
        plug_stop(running);   /* the last case's link goes before its fakes are reset */
    }
    hp_pump();
    fake_reset_all();
    fake_join_reset();
    fake_tcp_set_up(ESP_OK);
    fake_ident_provision();
    fake_keep_seed("mqtt-link", "uri", "ws://192.168.1.20:8123/p");
    fake_keep_seed("mqtt-link", "id", "panel_a");
    fake_keep_seed_secret("mqtt-link", "pass", "pw");
    if (server[0]) {
        fake_keep_seed("mqtt-link", "server", server);
        fake_keep_seed_secret("mqtt-link", "pair", PROVED);
    }
    fake_join_answer("c3d4", "Cabin", "ws://192.168.1.30:8123/p");
    fake_join_answer("a1b2", "Home", "ws://192.168.1.21:8123/p");
    hp_boot();
    s_lost_us = esp_timer_get_time();
    until(1);
    fake_mqtt_connect();
    fake_mqtt_disconnect();
    s_lost_us = esp_timer_get_time();
}

static void moved(void)
{
    boot("a1b2");
    until(118);
    hp_eq_int(fake_join_browses(), 0, "a server gone for less than two minutes is not looked for");
    until(124);
    hp_eq_int(fake_join_browses(), 1, "after two minutes the panel looks for it");
    hp_eq_str(fake_mqtt_last_uri(), "ws://192.168.1.21:8123/p", "it reaches the server with Home's id, not Cabin");
    hp_eq_str(fake_mqtt_last_username(), "guest", "as a guest, so its login stays unsent");
    char announced[1024];
    const char *before = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/announce", NULL, NULL);
    snprintf(announced, sizeof announced, "%s", before ? before : "");
    fake_mqtt_connect();
    hp_eq_str(fake_mqtt_last_subscribe_topic(), DOWN, "it listens on dn/verify alone");
    const char *asked = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/verify", NULL, NULL);
    hp_check(asked && !strncmp(asked, "{\"nonce\":\"", 10) && strlen(asked) == 44, "and asks with a 32-hex nonce");
    const char *after = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/announce", NULL, NULL);
    hp_eq_str(after ? after : "", announced, "and announces nothing");
    hp_check(!cap_mqtt_join_read(&(cap_mqtt_join_t) {0}), "a seek shows no screen");
    fake_join_mac_matches(true);
    fake_mqtt_deliver(DOWN, PROVED);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "ws://192.168.1.21:8123/p", "the proved new address is kept");
    until(128);
    hp_eq_str(fake_mqtt_last_uri(), "ws://192.168.1.21:8123/p", "the link dials it");
    hp_eq_str(fake_mqtt_last_username(), "panel_a", "as itself");
    hp_eq_int(fake_mqtt_live_clients(), 1, "and the guest session is gone");
}

/* esp-mqtt raises DISCONNECTED after every failed reconnect, about every 10 s: the two minutes count from the drop. */
static void retrying(void)
{
    boot("a1b2");
    for (int second = 10; second <= 110; second += 10) {
        until(second);
        fake_mqtt_disconnect();
    }
    until(124);
    hp_eq_int(fake_join_browses(), 1, "a broker that keeps failing its reconnects is looked for after two minutes");
}

static void refused(void)
{
    boot("a1b2");
    until(124);
    fake_mqtt_connect();
    fake_join_mac_matches(false);
    fake_mqtt_deliver(DOWN, PROVED);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "ws://192.168.1.20:8123/p", "an answer without the key's proof moves nothing");
    until(126);
    hp_eq_int(fake_mqtt_live_clients(), 2, "nor ends the wait for the real answer");
    until(132);
    hp_eq_int(fake_mqtt_live_clients(), 1, "the seek ends at the deadline and only the link's own client is left");
    hp_check(cap_mqtt_forgettable(), "and Settings still offers Forget server, the way to a new join");
    until(236);
    hp_eq_int(fake_join_browses(), 1, "the next seek waits two minutes");
    until(246);
    hp_eq_int(fake_join_browses(), 2, "and then looks again");
}

/* A fake answer with Home's id that comes first hides nothing: once it proves no key, the real Home is tried. */
static void fake_first(void)
{
    boot("a1b2");
    fake_join_reset();
    fake_join_answer("a1b2", "Home", "ws://192.168.1.66:8123/p");
    fake_join_answer("a1b2", "Home", "ws://192.168.1.21:8123/p");
    until(124);
    hp_eq_str(fake_mqtt_last_uri(), "ws://192.168.1.66:8123/p", "the first answer with Home's id is tried first");
    fake_mqtt_connect();
    fake_join_mac_matches(false);
    fake_mqtt_deliver(DOWN, PROVED);
    until(132);
    hp_eq_str(fake_mqtt_last_uri(), "ws://192.168.1.21:8123/p", "without the key's proof the next one is tried");
    fake_mqtt_connect();
    fake_join_mac_matches(true);
    fake_mqtt_deliver(DOWN, PROVED);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "ws://192.168.1.21:8123/p", "and the real Home is kept");
}

/* A guest broker that keeps dropping and accepting gains no time: the answer is due 5 s after the first accept. */
static void flapping(void)
{
    boot("a1b2");
    until(124);
    fake_mqtt_connect();
    until(127);
    fake_mqtt_disconnect();
    fake_mqtt_connect();
    fake_join_mac_matches(true);
    hp_advance_ms(2500);
    fake_mqtt_deliver(DOWN, PROVED);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "ws://192.168.1.20:8123/p", "a reconnect does not push the deadline");
}

static void late(void)
{
    boot("a1b2");
    until(124);
    fake_mqtt_connect();
    fake_join_mac_matches(true);
    hp_advance_ms(5100);
    fake_mqtt_deliver(DOWN, PROVED);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "ws://192.168.1.20:8123/p", "a proof later than 5 s moves nothing");
}

#define PIN "pin:" PROVED
#define KEPT "wss://192.168.1.20:8123/p"
#define MOVED "wss://192.168.1.21:8123/p"

/* Home kept over HTTPS with PIN, two minutes silent, and what the next browse finds. */
static void boot_secure(const char *uri, const char *secure)
{
    boot("a1b2");
    fake_keep_seed("mqtt-link", "uri", KEPT);
    fake_keep_seed("mqtt-link", "cn", PIN);
    plug_stop(plug_find("mqtt-link"));
    plug_start(plug_find("mqtt-link"));
    until(1);
    fake_mqtt_connect();
    fake_mqtt_disconnect();
    s_lost_us = esp_timer_get_time();
    fake_join_reset();
    fake_join_answer_secure("a1b2", "Home", uri, secure);
    fake_join_mac_matches(true);
    until(124);
}

/* A panel kept on HTTPS never falls back to plain HTTP, and takes a new address only with the certificate it knows. */
static void secure(void)
{
    boot_secure("ws://192.168.1.21:8123/p", "");
    hp_eq_str(fake_mqtt_last_uri(), KEPT, "a record without HTTPS is not dialed, not even as a guest");
    boot_secure("ws://192.168.1.21:8123/p", MOVED);
    hp_eq_str(fake_mqtt_last_uri(), MOVED, "one that offers both is dialed over HTTPS");
    fake_mqtt_connect();
    fake_mqtt_deliver(DOWN, PROVED);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), KEPT, "a proof that names no certificate moves nothing");
    fake_mqtt_deliver(DOWN, PROVED "." PIN);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), MOVED, "with the certificate it knows the address is kept");
    until(128);
    hp_eq_str(fake_mqtt_last_username(), "panel_a", "and dialed as itself");
    boot_secure(MOVED, MOVED);
    fake_mqtt_connect();
    fake_mqtt_deliver(DOWN, PROVED ".name:home.example.org");
    until(128);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), KEPT, "another certificate moves nothing, though the server is the right one");
    hp_eq_str(fake_keep_peek("mqtt-link", "cn", NULL), PIN, "and is not kept");
    const char *why = NULL;
    hp_eq_int(cap_mqtt_state(&why), CAP_MQTT_REFUSED, "the panel says so");
    hp_check(why && strstr(why, "certificate has changed"), "and why");
}

/* A server that went over to HTTPS alone is followed there. */
static void plain_to_secure(void)
{
    boot("a1b2");
    fake_join_reset();
    fake_join_answer_secure("a1b2", "Home", MOVED, MOVED);
    until(124);
    fake_mqtt_connect();
    fake_join_mac_matches(true);
    fake_mqtt_deliver(DOWN, PROVED "." PIN);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), MOVED, "the HTTPS address is kept");
    hp_eq_str(fake_keep_peek("mqtt-link", "cn", NULL), PIN, "with its certificate");
}

/* Integration 0.3.0 with its own broker proves the key the same way: a panel updated before it still follows it. */
static void broker_moved(void)
{
    boot("a1b2");
    fake_join_reset();
    fake_join_answer_outdated("a1b2", "Home", "mqtt://192.168.1.21:1883");
    until(124);
    hp_eq_str(fake_mqtt_last_uri(), "mqtt://192.168.1.21:1883", "a server that cannot pair is still found again");
    fake_mqtt_connect();
    fake_join_mac_matches(true);
    fake_mqtt_deliver(DOWN, PROVED);
    hp_eq_str(fake_keep_peek("mqtt-link", "uri", NULL), "mqtt://192.168.1.21:1883", "and its proved address is kept");
}

static void typed(void)
{
    boot("");
    until(300);
    hp_eq_int(fake_join_browses(), 0, "a broker from the setup page is never looked for");
    hp_check(cap_mqtt_forgettable(), "an install link's WebSocket can be forgotten from Settings, the way out of a certificate that lapsed (SEC-65)");
    hp_check(!cap_mqtt_join_open() , "and it is no pairing in progress");
}

/* @req PROV-5 @req UI-212. A person's own MQTT server is left from Settings, the only way back to a code without a reset. */
static void own_server(const char *uri)
{
    static const char *const kept[] = {"uri", "id", "pass", "cn", "claim"};
    boot("");
    fake_keep_seed("mqtt-link", "uri", uri);
    fake_keep_seed("mqtt-link", "cn", PIN);
    fake_keep_seed_secret("mqtt-link", "claim", "c1");
    hp_check(cap_mqtt_forgettable(), uri);
    hp_check(cap_mqtt_forget(), "a person's own MQTT server is erased by Forget server");
    for (size_t index = 0; index < sizeof kept / sizeof kept[0]; index++) {
        hp_check(fake_keep_peek("mqtt-link", kept[index], NULL) == NULL, kept[index]);
    }
    hp_check(!cap_mqtt_forgettable(), "then there is none left to forget");
    plug_stop(plug_find("mqtt-link"));
    hp_boot();
    hp_check(cap_mqtt_join_open(), "and after the restart the panel joins as a new one");
}

/* @req SEC-65. A certificate outside its dates leaves the panel refused with the reason said, and forgettable. */
static void lapsed_certificate(void)
{
    static const struct { int flags; const char *said; } cases[] = {
        {MBEDTLS_X509_BADCERT_EXPIRED, "the certificate has expired"},
        {MBEDTLS_X509_BADCERT_FUTURE, "the certificate is not valid yet"},
        {MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_NOT_TRUSTED, "the certificate is not valid"},
        {MBEDTLS_X509_BADCERT_NOT_TRUSTED, "the certificate is not valid"},
        {0, "the certificate is not valid"},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        boot("");
        fake_keep_seed("mqtt-link", "uri", "wss://home.example.org:443/api/lumilang/mqtt");
        fake_keep_seed("mqtt-link", "cn", "name:home.example.org");
        plug_stop(plug_find("mqtt-link"));
        plug_start(plug_find("mqtt-link"));
        until(2);
        fake_mqtt_handshake_flags(-MBEDTLS_ERR_X509_CERT_VERIFY_FAILED, cases[index].flags);
        const char *why = NULL;
        hp_eq_int(cap_mqtt_state(&why), CAP_MQTT_REFUSED, "a certificate that fails its check refuses the link");
        hp_eq_str(why, cases[index].said, "and says which way");
        hp_check(cap_mqtt_forgettable(), "with Forget server offered");
    }
}

/* @req SEC-65. A person's own mqtts:// broker whose certificate lapsed says so on the glass and keeps Forget server; it is
 * refused where it connected before, so silence would leave the person with "Connecting". Other faults of it stay as they were. */
static void own_broker_lapsed(void)
{
    static const struct { int flags; const char *said; } cases[] = {
        {MBEDTLS_X509_BADCERT_EXPIRED, "the certificate has expired"},
        {MBEDTLS_X509_BADCERT_FUTURE, "the certificate is not valid yet"},
        {MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_NOT_TRUSTED, NULL},
        {MBEDTLS_X509_BADCERT_NOT_TRUSTED, NULL},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        boot("");
        fake_keep_seed("mqtt-link", "uri", "mqtts://192.168.1.20:8883");
        plug_stop(plug_find("mqtt-link"));
        plug_start(plug_find("mqtt-link"));
        until(2);
        fake_mqtt_handshake_flags(-MBEDTLS_ERR_X509_CERT_VERIFY_FAILED, cases[index].flags);
        const char *why = NULL;
        bool refused = cap_mqtt_state(&why) == CAP_MQTT_REFUSED;
        hp_check(refused == (cases[index].said != NULL), "only the dates refuse a person's own broker by name");
        if (cases[index].said) hp_eq_str(why, cases[index].said, "and the glass says which way");
        hp_check(cap_mqtt_forgettable(), "with Forget server offered");
        fake_mqtt_handshake_flags(-MBEDTLS_ERR_X509_CERT_VERIFY_FAILED, MBEDTLS_X509_BADCERT_NOT_TRUSTED);
        hp_eq_int(cap_mqtt_state(&why), CAP_MQTT_REACHING, "renewed by an authority it does not know: the date is no longer the reason");
    }
}

int main(void)
{
    moved();
    retrying();
    refused();
    fake_first();
    broker_moved();
    flapping();
    late();
    typed();
    own_server("mqtt://192.168.1.20:1883");
    own_server("mqtts://192.168.1.20:8883");
    own_server("ws://192.168.1.20:8123/p");
    own_server("wss://home.example.org:443/api/lumilang/mqtt");
    lapsed_certificate();
    own_broker_lapsed();
    secure();
    plain_to_secure();
    return hp_done("mqtt-link finds its LAN server again by its id (plugin)");
}
