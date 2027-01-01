/* @req SEC-65 @req SEC-40
 * The setup screen of a panel whose server's certificate is outside its dates: what is wrong, and the way out at the
 * glass, in English and German.
 *
 *     python3 plugin/host/harness.py test lumilang-remote
 */
/* host-def: -UMQTT_LINK_URI */
#include <string.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "plug.h"
#include "test_lumilang_remote_common.h"

/* mbedTLS's numbers, which the mqtt-link plugin reads (an expired certificate, one not yet valid, one no authority vouches for). */
#define VERIFY_FAILED (-0x2700)
#define BADCERT_EXPIRED 0x01
#define BADCERT_FUTURE 0x200
#define BADCERT_NOT_TRUSTED 0x08

static const char *s_language = "en";
const char *plug_language(void) { return s_language; }

static void start(const char *uri, const char *check)
{
    fake_reset_all();
    fake_captime_provide_defaults();
    fake_captime_answers(1798588800);   /* the panel's clock: 2026-12-30 00:00 UTC */
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    fake_keep_seed("mqtt-link", "uri", uri);
    if (check) fake_keep_seed("mqtt-link", "cn", check);
    else fake_keep_seed("mqtt-link", "own", "1");   /* a server the person typed */
    fake_keep_seed("mqtt-link", "id", "panel_a");
    fake_keep_seed_secret("mqtt-link", "pass", "pw");
    plug_stop(plug_find("mqtt-link"));
    plug_start(plug_find("mqtt-link"));
    pass();
    hp_open("lumilang-remote");
    pass();
}

static const char *s_day = "";   /* the panel's date as the screen shows it */

static void refused_with(int flags, const char *title, const char *line_form, const char *what)
{
    fake_mqtt_handshake_flags(-VERIFY_FAILED, flags);
    pass();
    char line[200];
    snprintf(line, sizeof line, line_form, s_day);
    hp_eq_str(hp_state_str("sys_icon"), "mdi:alert-circle", what);
    hp_eq_str(hp_state_str("sys_title"), title, what);
    const char *detail = hp_state_str("sys_detail");
    hp_check(detail && !strcmp(detail, line), "%s: the line under it (was: %s)", what, detail ? detail : "(none)");
    hp_check(!detail || (!strstr(detail, "orget") && !strstr(detail, "ergiss")), "%s: it does not suggest forgetting the server", what);
}

static void shows_key(const char *key)
{
    hp_eq_str(hp_state_str("sys_key"), key, "with the key that changes the address");
}

int main(void)
{
    s_day = "2026-12-30";
    start("wss://home.example.org:443/api/lumilang/mqtt", "name:home.example.org");
    refused_with(BADCERT_EXPIRED, "Certificate expired",
                 "Panel's date: %s. If that is right, check the server's certificate.",
                 "an expired certificate");
    fake_mqtt_connect();
    pass();
    s_language = "de";
    refused_with(BADCERT_EXPIRED, "Zertifikat abgelaufen",
                 "Datum des Panels: %s. Stimmt das Datum, prüfe das Zertifikat des Servers.",
                 "the same in German");
    fake_mqtt_connect();
    pass();
    s_language = "en";
    refused_with(BADCERT_FUTURE, "Certificate not valid yet",
                 "Panel's date: %s. If that is right, check the server's certificate.",
                 "one not yet valid");
    fake_mqtt_connect();
    pass();
    refused_with(BADCERT_NOT_TRUSTED, "Server could not be proved",
                 "Check the network: someone may be interfering.", "one no authority vouches for");
    fake_mqtt_connect();
    pass();
    s_language = "de";
    refused_with(BADCERT_NOT_TRUSTED, "Server nicht bestätigt",
                 "Prüfe das Netzwerk: jemand könnte stören.", "the same in German, not proved");
    start("mqtts://mqtt.example.org:8883", NULL);
    fake_mqtt_connect();
    pass();
    refused_with(BADCERT_NOT_TRUSTED, "Server nicht bestätigt",
                 "Sein Zertifikat muss von einer öffentlichen Stelle sein. Ein eigenes geht nicht.", "a typed server with a certificate of its own");
    shows_key("Ändern");
    s_language = "en";
    start("mqtts://mqtt.example.org:8883", NULL);
    fake_mqtt_connect();
    pass();
    refused_with(BADCERT_NOT_TRUSTED, "Server could not be proved",
                 "Its certificate must come from a public authority. A private one does not work.", "the same in English");
    return hp_done("lumilang-remote says what is wrong with a certificate and the way out (plugin)");
}
