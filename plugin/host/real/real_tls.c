/* @req PLG-21 @req SEC-37. real_tls.h over the IDF tree's mbedTLS.
 * @mirrors ESP-IDF v6 esp_tls_mbedtls.c set_client_config(): the name, the defaults, VERIFY_REQUIRED, then the hook,
 * whose result is ignored; and esp_crt_bundle_attach(), its authorities read from a file instead of the image. */
#include "real_tls.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>

#include "esp_crt_bundle.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

struct real_tls {
    int socket_id;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
};

/* The authorities a panel knows: PANEL_AUTHORITIES, else the system's. */
esp_err_t esp_crt_bundle_attach(void *conf)
{
    static mbedtls_x509_crt s_authorities;
    if (!s_authorities.raw.p) {
        const char *file = getenv("PANEL_AUTHORITIES");
        mbedtls_x509_crt_init(&s_authorities);
        if (mbedtls_x509_crt_parse_file(&s_authorities, file ? file : "/etc/ssl/certs/ca-certificates.crt") < 0) {
            return ESP_FAIL;
        }
    }
    mbedtls_ssl_conf_ca_chain(conf, &s_authorities, NULL);
    return ESP_OK;
}

/* @mirrors esp_crt_bundle.c esp_crt_verify_callback(): the bundle's verdict on a chain. Here mbedTLS has judged the chain against the
 * authorities file itself, and the flags it left are the verdict; panel/main/tls_dates.c calls this after it has decided on the dates. */
int esp_crt_verify_callback(void *buffer, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    (void) buffer;
    (void) certificate;
    (void) depth;
    (void) flags;
    return 0;
}

static int bytes_send(void *context, const unsigned char *bytes, size_t length)
{
    ssize_t sent = send(((real_tls_t *) context)->socket_id, bytes, length, MSG_NOSIGNAL);
    return sent >= 0 ? (int) sent : errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int bytes_receive(void *context, unsigned char *bytes, size_t length)
{
    ssize_t got = recv(((real_tls_t *) context)->socket_id, bytes, length, 0);
    return got >= 0 ? (int) got : errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

real_tls_t *real_tls_open(int socket_id, const char *name, esp_err_t (*attach)(void *conf))
{
    real_tls_t *tls = calloc(1, sizeof *tls);
    if (!tls || !attach || psa_crypto_init() != PSA_SUCCESS) {
        free(tls);
        return NULL;
    }
    tls->socket_id = socket_id;
    mbedtls_ssl_init(&tls->ssl);
    mbedtls_ssl_config_init(&tls->config);
    if (mbedtls_ssl_config_defaults(&tls->config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) {
        real_tls_close(tls);
        return NULL;
    }
    mbedtls_ssl_conf_max_tls_version(&tls->config, MBEDTLS_SSL_VERSION_TLS1_2);   /* as every image is built */
    mbedtls_ssl_conf_authmode(&tls->config, MBEDTLS_SSL_VERIFY_REQUIRED);
    attach(&tls->config);
    if (mbedtls_ssl_setup(&tls->ssl, &tls->config) || mbedtls_ssl_set_hostname(&tls->ssl, name)) {
        real_tls_close(tls);
        return NULL;
    }
    mbedtls_ssl_set_bio(&tls->ssl, tls, bytes_send, bytes_receive, NULL);
    return tls;
}

static bool waits(int result)
{
    return result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE || result == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET;
}

int real_tls_step(real_tls_t *tls)
{
    int result = mbedtls_ssl_handshake(&tls->ssl);
    return !result ? 1 : waits(result) ? 0 : result;
}

static long moved(int result)
{
    if (result >= 0 || !waits(result)) {
        return result > 0 ? result : 0;
    }
    errno = EAGAIN;
    return -1;
}

long real_tls_read(real_tls_t *tls, void *bytes, size_t length) { return moved(mbedtls_ssl_read(&tls->ssl, bytes, length)); }
long real_tls_write(real_tls_t *tls, const void *bytes, size_t length) { return moved(mbedtls_ssl_write(&tls->ssl, bytes, length)); }

void real_tls_close(real_tls_t *tls)
{
    if (tls) {
        mbedtls_ssl_free(&tls->ssl);
        mbedtls_ssl_config_free(&tls->config);
        free(tls);
    }
}
