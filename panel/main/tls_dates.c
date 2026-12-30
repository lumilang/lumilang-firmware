/* @req SEC-65 */
#include "tls_dates.h"

#include "esp_log.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509.h"
#include "mbedtls/x509_crt.h"
#include "esp_timer.h"
#include "panel_time.h"

static const char *TAG = "tls.dates";

/* esp_crt_bundle.c's: the chain against the bundle's authorities, and the one verify hook of a connection that uses it. */
esp_err_t __real_esp_crt_bundle_attach(void *config);
int esp_crt_verify_callback(void *buffer, mbedtls_x509_crt *certificate, int depth, uint32_t *flags);

#define DATE_FLAGS (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE)

bool tls_dates_clock_known(time_t *now)
{
    time_t seconds;
    /* A time the clock chip held, or one that outlived a software restart, is not an answer (panel_time.c): it would judge a new certificate not yet valid. */
    if (!panel_time_answered() || !panel_time_now(&seconds) || seconds < PANEL_TIME_FLOOR) return false;
    if (now) *now = seconds;
    return true;
}

/* Before the bundle's own hook, which stops at the first flag it does not know how to excuse. */
static volatile int s_last_flags;
static volatile int64_t s_last_flags_at;   /* microseconds since boot: another connection's refusal, older than this, is not the caller's */
#define FLAGS_FRESH_US 3000000

int tls_dates_last_flags(void)
{
    int flags = esp_timer_get_time() - s_last_flags_at < FLAGS_FRESH_US ? s_last_flags : 0;
    s_last_flags = 0;
    return flags;
}

static int dates_verdict(bool judge, void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    time_t now = 0;
    if (!judge || !tls_dates_clock_known(&now)) {
        *flags &= ~DATE_FLAGS;
    }
    int result = esp_crt_verify_callback(context, certificate, depth, flags);
    if (*flags & DATE_FLAGS) {
        s_last_flags = (int) (*flags & DATE_FLAGS);
        s_last_flags_at = esp_timer_get_time();
        panel_time_ask_again();   /* the clock may be what is wrong: asked at once, rate limited, judged again at the next handshake */
        ESP_LOGW(TAG, "a certificate of the chain (depth %d) is outside its dates by the clock, %lld (answered by %s)", depth, (long long) now,
                 panel_time_source() == PANEL_TIME_FROM_NTP ? "NTP" : "the server");
    }
    return result;
}

static int judged(void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    return dates_verdict(true, context, certificate, depth, flags);
}

static int not_judged(void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    return dates_verdict(false, context, certificate, depth, flags);
}

esp_err_t __wrap_esp_crt_bundle_attach(void *config)
{
    esp_err_t attached = __real_esp_crt_bundle_attach(config);
    s_last_flags = 0;   /* one verdict per connection */
    if (attached == ESP_OK && config) {
        mbedtls_ssl_conf_verify(config, judged, NULL);
    }
    return attached;
}

esp_err_t tls_dates_undated(void *config)
{
    esp_err_t attached = __real_esp_crt_bundle_attach(config);
    if (attached == ESP_OK && config) {
        mbedtls_ssl_conf_verify(config, not_judged, NULL);
    }
    return attached;
}

/* A connection that sets its own authorities and no hook (the fleet's broker, a log broker) is judged by mbedTLS itself; with no
 * clock known its two date flags are dropped here, after the library's verdict, and a verdict they alone made is undone. */
static int unknown_clock_forgives(int result, uint32_t *flags)
{
    if (result != MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || tls_dates_clock_known(NULL)) return result;
    *flags &= ~DATE_FLAGS;
    return *flags ? result : 0;
}

int __real_mbedtls_x509_crt_verify_restartable(mbedtls_x509_crt *crt, mbedtls_x509_crt *trust_ca, mbedtls_x509_crl *ca_crl,
                                               const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                               int (*f_vrfy)(void *, mbedtls_x509_crt *, int, uint32_t *), void *p_vrfy,
                                               mbedtls_x509_crt_restart_ctx *rs_ctx);

int __wrap_mbedtls_x509_crt_verify_restartable(mbedtls_x509_crt *crt, mbedtls_x509_crt *trust_ca, mbedtls_x509_crl *ca_crl,
                                               const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                               int (*f_vrfy)(void *, mbedtls_x509_crt *, int, uint32_t *), void *p_vrfy,
                                               mbedtls_x509_crt_restart_ctx *rs_ctx)
{
    int result = __real_mbedtls_x509_crt_verify_restartable(crt, trust_ca, ca_crl, profile, cn, flags, f_vrfy, p_vrfy, rs_ctx);
    return unknown_clock_forgives(result, flags);
}

#if defined(MBEDTLS_X509_TRUSTED_CERTIFICATE_CALLBACK)
int __real_mbedtls_x509_crt_verify_with_ca_cb(mbedtls_x509_crt *crt, mbedtls_x509_crt_ca_cb_t f_ca_cb, void *p_ca_cb,
                                              const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                              int (*f_vrfy)(void *, mbedtls_x509_crt *, int, uint32_t *), void *p_vrfy);

int __wrap_mbedtls_x509_crt_verify_with_ca_cb(mbedtls_x509_crt *crt, mbedtls_x509_crt_ca_cb_t f_ca_cb, void *p_ca_cb,
                                              const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                              int (*f_vrfy)(void *, mbedtls_x509_crt *, int, uint32_t *), void *p_vrfy)
{
    int result = __real_mbedtls_x509_crt_verify_with_ca_cb(crt, f_ca_cb, p_ca_cb, profile, cn, flags, f_vrfy, p_vrfy);
    return unknown_clock_forgives(result, flags);
}
#endif
