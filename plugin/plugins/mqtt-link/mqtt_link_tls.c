/* @req SEC-37 @req SEC-40. The certificate of a server dialed over wss://: the public authorities and a name, or the
 * SHA-256 of one certificate, as the pairing said (mqtt_link_keep.h, MQTT_LINK_KEEP_CN). A guest accepts any: the
 * exchange over it proves the server (mqtt_link_pair.h), and what it seals says which certificate to expect later. */
#include "mqtt_link_tls.h"

#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "hex_text.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mqtt_link_join.h"

static uint8_t s_pin[32];
static volatile bool s_changed;

bool tls_changed(void)
{
    return s_changed;
}

#if CONFIG_MBEDTLS_SSL_PROTO_TLS1_3
#error "mbedTLS 4 refuses a TLS 1.3 server that answers the record size asked for below"
#endif
/* A panel without PSRAM asks for 4 KB records; a full one's buffer goes to PSRAM where there is some. */
bool tls_records_fit(void *settings)
{
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) || !mbedtls_ssl_conf_max_frag_len(settings, MQTT_LINK_MFL);
}

/* From the root down to the server's own certificate at depth 0, the one the handshake proves it holds the key of. */
static int pin_check(void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    (void) context;
    uint8_t served[32];
    *flags = 0;   /* who signed it, its dates and its names say nothing about a pinned certificate */
    if (!depth) {
        bool same = join_sha256(certificate->raw.p, certificate->raw.len, served) && join_same(served, s_pin);
        *flags = same ? 0 : MBEDTLS_X509_BADCERT_NOT_TRUSTED;
        s_changed = !same;
    }
    return 0;
}

static int any_check(void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    (void) context;
    (void) certificate;
    (void) depth;
    *flags = 0;
    return 0;
}

/* esp-tls ignores what its hook returns: a hook that fails before the bundle is attached leaves no authority, and the
 * handshake is refused. */
static esp_err_t attach(void *settings, int (*check)(void *, mbedtls_x509_crt *, int, uint32_t *))
{
    esp_err_t attached = esp_crt_bundle_attach(settings);
    if (attached == ESP_OK && check) {
        mbedtls_ssl_conf_verify(settings, check, NULL);
    }
    return attached != ESP_OK || tls_records_fit(settings) ? attached : ESP_FAIL;
}

static esp_err_t attach_any(void *settings)
{
    return attach(settings, any_check);
}

static esp_err_t attach_pinned(void *settings)
{
    return attach(settings, pin_check);
}

static esp_err_t attach_named(void *settings)
{
    return attach(settings, NULL);
}

void tls_guest(esp_mqtt_client_config_t *config)
{
    config->broker.verification.crt_bundle_attach = attach_any;
}

bool tls_server(esp_mqtt_client_config_t *config, const char *check)
{
    s_changed = false;
    if (!strncmp(check, "pin:", 4)) {
        config->broker.verification.crt_bundle_attach = attach_pinned;
        return hex_decode_lowercase(check + 4, strlen(check + 4), s_pin, sizeof s_pin);
    }
    config->broker.verification.crt_bundle_attach = attach_named;
    config->broker.verification.common_name = !strncmp(check, "name:", 5) ? check + 5 : NULL;   /* else the address's own host */
    return true;
}
