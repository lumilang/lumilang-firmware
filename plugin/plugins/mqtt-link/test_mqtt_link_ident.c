/* @req SEC-10
 *
 * With an issued certificate and valid time, mqtt-link dials mTLS as the panel: certificate and key, no
 * password. Without time it waits and does not burn its start retries. It logs no key byte. Its esp-tls hook pins
 * the broker CA and, on a heap without PSRAM, asks for 4 KB records (HW-19).
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_ident.h"
#include "esp_log.h"
#include "fakes.h"
#include "hostplug.h"
#include "mbedtls/ssl.h"

static void wait_tick(void)
{
    hp_advance_ms(1000);
    hp_tick();
}

static void use_nothing(void *ctx, const uint8_t *c, size_t cl, const uint8_t *k, size_t kl)
{
    (void) ctx; (void) c; (void) cl; (void) k; (void) kl;
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtts://203.0.113.7:31204");
    fake_keep_seed("mqtt-link", "id", "12345678");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");

    /* A panel with a certificate but no time yet: the plugin starts and waits. */
    fake_captime_provide_defaults();
    fake_captime_answers(1800000000);
    hp_check(cap_ident_make() == ESP_OK && cap_ident_state() == CAP_IDENT_KEY_MADE, "a key is made with time");
    uint8_t cert[CAP_IDENT_CERT_MAX];
    size_t n = fake_ident_issue(cert, sizeof cert);
    hp_check(cap_ident_cert_set(cert, n) == ESP_OK && cap_ident_state() == CAP_IDENT_CERTIFIED, "and certified");
    fake_captime_reset();                 /* a reboot: the clock is 1970 until SNTP */

    hp_capture();
    host_log_level = ESP_LOG_VERBOSE;
    hp_check(hp_boot() == 0, "mqtt-link starts without time (PLG-37)");
    for (int i = 0; i < 12; i++) {
        wait_tick();
    }
    hp_eq_int(fake_mqtt_init_calls(), 0, "no client is built while the time is unknown");

    fake_captime_answers(1800000100);
    wait_tick();
    hp_eq_int(fake_mqtt_live_clients(), 1, "the client starts once the time is valid, retries unspent");
    const uint8_t *c, *k;
    size_t cl = fake_mqtt_last_cert(&c), kl = fake_mqtt_last_key(&k);
    hp_check(cl == n && memcmp(c, cert, n) == 0, "it presents the issued certificate");
    hp_check(kl > 0 && fake_ident_holds(k, kl), "and the stored key");
    hp_eq_str(fake_mqtt_last_username(), "", "no username");
    hp_check(!fake_mqtt_last_had_password(), "and no password: the certificate is the credential");
    mbedtls_ssl_config conf;
    hp_check(fake_mqtt_tls_conf(&conf) == ESP_OK && !fake_mqtt_last_ca_buf(), "the TLS hook takes the CA path");
    hp_check(conf.ca_chain && conf.ca_chain->raw.p && strstr((char *) conf.ca_chain->raw.p, "BEGIN CERTIFICATE"),
             "and still pins the broker CA");
    hp_eq_int(conf.mfl_code, MBEDTLS_SSL_MAX_FRAG_LEN_4096, "with records of at most 4 KB");
    fake_heap_spiram_free = 8u << 20;
    hp_check(fake_mqtt_tls_conf(&conf) == ESP_OK && conf.ca_chain, "with PSRAM it pins the CA too");
    hp_eq_int(conf.mfl_code, MBEDTLS_SSL_MAX_FRAG_LEN_NONE, "and leaves records full-size, their buffer in PSRAM");
    fake_heap_spiram_free = 0;

    uint8_t key_copy[64];
    memcpy(key_copy, k, kl < sizeof key_copy ? kl : sizeof key_copy);
    char *said = hp_uncapture();
    host_log_level = ESP_LOG_WARN;
    hp_check(said && !strstr(said, "s3cret") && !memmem(said, strlen(said), key_copy, kl), "no log line carries a secret");
    free(said);

    hp_check(cap_ident_tls_acquire(use_nothing, NULL) == ESP_ERR_INVALID_STATE, "the identity is lent once at a time");
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "a stop is allowed");
    hp_eq_int(fake_mqtt_live_clients(), 0, "it destroys its client");
    hp_check(cap_ident_tls_acquire(use_nothing, NULL) == ESP_OK, "and gives the identity back");
    cap_ident_tls_release();

    /* A reset panel is back on its password. */
    cap_ident_reset();
    hp_check(plug_start(plug_find("mqtt-link")) == ESP_OK, "restarts");
    wait_tick();   /* the new key is made on the worker; its answer is taken on the next pass */
    wait_tick();
    hp_eq_str(fake_mqtt_last_username(), "12345678", "with no identity it authenticates as before");
    hp_check(fake_mqtt_last_had_password(), "by password");

    return hp_done("mqtt-link presents the panel's certificate (plugin)");
}
