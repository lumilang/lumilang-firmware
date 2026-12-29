/* @req SEC-65 @req SEC-40
 * The setup screen of a panel whose server's certificate is outside its dates: what is wrong, and the way out at the
 * glass, in English and German.
 *
 *     python3 plugin/host/harness.py test lumilang-remote
 */
/* host-def: -UMQTT_LINK_URI */
#include <string.h>

#include "mbedtls/x509_crt.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "plug.h"
#include "test_lumilang_remote_common.h"

static const char *s_language = "en";
const char *plug_language(void) { return s_language; }

static void start(const char *uri, const char *check)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    fake_keep_seed("mqtt-link", "uri", uri);
    fake_keep_seed("mqtt-link", "cn", check);
    fake_keep_seed("mqtt-link", "id", "panel_a");
    fake_keep_seed_secret("mqtt-link", "pass", "pw");
    plug_stop(plug_find("mqtt-link"));
    plug_start(plug_find("mqtt-link"));
    pass();
    hp_open("lumilang-remote");
    pass();
}

static void refused_with(int flags, const char *title, const char *line, const char *what)
{
    fake_mqtt_handshake_flags(-MBEDTLS_ERR_X509_CERT_VERIFY_FAILED, flags);
    pass();
    hp_eq_str(hp_state_str("sys_icon"), "mdi:alert-circle", what);
    hp_eq_str(hp_state_str("sys_title"), title, what);
    const char *detail = hp_state_str("sys_detail");
    hp_check(detail && !strcmp(detail, line), "%s: the line under it (was: %s)", what, detail ? detail : "(none)");
}

int main(void)
{
    start("wss://home.example.org:443/api/lumilang/mqtt", "name:home.example.org");
    refused_with(MBEDTLS_X509_BADCERT_EXPIRED, "Certificate expired",
                 "Renew the certificate of Home Assistant, or forget this server in Settings.", "an expired certificate");
    fake_mqtt_connect();
    pass();
    s_language = "de";
    refused_with(MBEDTLS_X509_BADCERT_EXPIRED, "Zertifikat abgelaufen",
                 "Erneuere das Zertifikat von Home Assistant oder vergiss den Server in den Einstellungen.", "the same in German");
    fake_mqtt_connect();
    pass();
    s_language = "en";
    refused_with(MBEDTLS_X509_BADCERT_FUTURE, "Certificate not valid yet",
                 "The panel's clock or the certificate is off. It keeps trying, or forget this server in Settings.", "one not yet valid");
    fake_mqtt_connect();
    pass();
    refused_with(MBEDTLS_X509_BADCERT_NOT_TRUSTED, "The connection is not trusted",
                 "The certificate is not valid. Forget this server in Settings and pair again.", "one no authority vouches for");
    return hp_done("lumilang-remote says what is wrong with a certificate and the way out (plugin)");
}
