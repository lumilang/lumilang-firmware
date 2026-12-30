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

/* The bundle's own verdict runs with the date flags taken off, so that a certificate whose authority it knows is trusted as it would be
 * on time; the flags are put back after it, so the certificate is still refused. What the dates alone refuse is then told apart,
 * at the end of the chain (final_verdict), from what an authority nobody vouches for would have refused anyway. */
static int dates_verdict(bool judge, void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    if (!judge || !tls_dates_clock_known(NULL)) {
        *flags &= ~DATE_FLAGS;
        return esp_crt_verify_callback(context, certificate, depth, flags);
    }
    /* The bundle's synthetic root (no raw bytes, no validity window) is left to the bundle, which clears the date flags mbedTLS puts on it. */
    if (certificate->raw.p == NULL) return esp_crt_verify_callback(context, certificate, depth, flags);
    uint32_t dates = *flags & DATE_FLAGS;
    *flags &= ~DATE_FLAGS;
    int result = esp_crt_verify_callback(context, certificate, depth, flags);
    *flags |= dates;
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

/* The end of every verification the image makes. A clock not known drops the two date flags after the library's verdict and undoes a
 * verdict they alone made (a connection that sets its own authorities and no hook is judged by mbedTLS itself). A clock known and
 * date flags alone, with the chain and the name vouched for, is a refusal the clock may be the cause of: the reason is kept for the
 * screen and NTP is asked again; a certificate no authority vouches for is not reported as expired, and does not ask. */
static int final_verdict(int result, uint32_t *flags)
{
    if (result != MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) return result;
    s_last_flags = 0;   /* a connection with its own authorities attaches no bundle, so an earlier verdict ends here */
    time_t now = 0;
    if (!tls_dates_clock_known(&now)) {
        *flags &= ~DATE_FLAGS;
        return *flags ? result : 0;
    }
    if ((*flags & DATE_FLAGS) && !(*flags & ~DATE_FLAGS)) {
        s_last_flags = (int) (*flags & DATE_FLAGS);
        s_last_flags_at = esp_timer_get_time();
        panel_time_ask_again();   /* the clock may be what is wrong: asked at once, rate limited, judged again at the next handshake */
        ESP_LOGW(TAG, "the certificate is outside its dates by the clock, %lld (answered by %s)", (long long) now,
                 panel_time_source() == PANEL_TIME_FROM_NTP ? "NTP" : "the server");
    }
    return result;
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
    return final_verdict(result, flags);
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
    return final_verdict(result, flags);
}
#endif
