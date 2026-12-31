/* @req SEC-65 */
#include "tls_dates.h"

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509.h"
#include "mbedtls/x509_crt.h"
#include "esp_timer.h"
#include "panel_time.h"

static const char *TAG = "tls.dates";

/* esp_crt_bundle.c's: the one verify hook of a connection that uses the public authorities. */
int esp_crt_verify_callback(void *buffer, mbedtls_x509_crt *certificate, int depth, uint32_t *flags);

static bool clock_known(time_t *now)
{
    /* A time the clock chip held, or one that outlived a software restart, is not an answer (panel_time.c): it would judge a new certificate not yet valid. */
    return panel_time_answered() && panel_time_now(now) && *now >= PANEL_TIME_FLOOR;
}

/* The date flag of the last verification, when the dates alone refused it, and when that was (1024 us since boot). */
static volatile int s_last_flags;
static volatile uint32_t s_last_flags_at;
#define FLAGS_FRESH 2930u   /* three seconds: an older refusal is another connection's */

static uint32_t since_boot(void)
{
    return (uint32_t) (esp_timer_get_time() >> 10);
}

int tls_dates_last_flags(void)
{
    int flags = since_boot() - s_last_flags_at < FLAGS_FRESH ? s_last_flags : 0;
    s_last_flags = 0;
    return flags;
}

/* A firmware transfer's hook: the bundle's verdict under another name, which is what says that no date is judged. */
static int undated(void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    return esp_crt_verify_callback(context, certificate, depth, flags);
}

esp_err_t tls_dates_undated(void *config)
{
    esp_err_t attached = esp_crt_bundle_attach(config);
    if (attached == ESP_OK && config) {
        mbedtls_ssl_conf_verify(config, undated, NULL);
    }
    return attached;
}

typedef int (*verify_hook_t)(void *, mbedtls_x509_crt *, int, uint32_t *);

/* One verification whose dates are judged: the connection's own hook, the panel's time, and what the dates of the chain are found to be. */
typedef struct {
    verify_hook_t hook;
    void *context;
    mbedtls_x509_time now;
    uint32_t dates;
} verification_t;

/* mbedTLS's own check of a certificate's dates is off in the image (it reads a clock that may not be set): each certificate of the chain is
 * compared here. The bundle's synthetic root (no raw bytes) has no dates. The connection's hook decides on the rest as ever, so what
 * the dates alone refuse is told apart from what no authority vouches for. */
static int with_dates(void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    verification_t *run = context;
    if (certificate->raw.p) {
        if (mbedtls_x509_time_cmp(&certificate->valid_to, &run->now) < 0) run->dates |= MBEDTLS_X509_BADCERT_EXPIRED;
        if (mbedtls_x509_time_cmp(&certificate->valid_from, &run->now) > 0) run->dates |= MBEDTLS_X509_BADCERT_FUTURE;
    }
    return run->hook ? run->hook(run->context, certificate, depth, flags) : 0;
}

/* The dates are judged for the public authorities and for a connection that sets its own authorities and no hook, once the clock is known;
 * any other hook (a pin, a guest's exchange, a firmware transfer) decides by itself and is left in place. */
static void begin(verification_t *run, verify_hook_t *hook, void **context)
{
    time_t seconds;
    struct tm now;
    run->dates = 0;
    if ((*hook && *hook != esp_crt_verify_callback) || !clock_known(&seconds)) return;
    gmtime_r(&seconds, &now);
    run->now = (mbedtls_x509_time){now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec};
    run->hook = *hook;
    run->context = *context;
    *hook = with_dates;
    *context = run;
}

/* Dates that are all that is wrong are a refusal the clock may be the cause of: the reason is kept for the screen and NTP is asked again. */
static int judged(int result, uint32_t *flags, const verification_t *run)
{
    s_last_flags = 0;
    if (!run->dates || (result && result != MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)) return result;
    if (!*flags) {
        s_last_flags = (int) run->dates;
        s_last_flags_at = since_boot();
        ESP_LOGW(TAG, "outside its dates%s", panel_time_ask_again() ? ", asking NTP again" : "");
    }
    *flags |= run->dates;
    return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
}

int __real_mbedtls_x509_crt_verify_restartable(mbedtls_x509_crt *crt, mbedtls_x509_crt *trust_ca, mbedtls_x509_crl *ca_crl,
                                               const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                               verify_hook_t f_vrfy, void *p_vrfy, mbedtls_x509_crt_restart_ctx *rs_ctx);

int __wrap_mbedtls_x509_crt_verify_restartable(mbedtls_x509_crt *crt, mbedtls_x509_crt *trust_ca, mbedtls_x509_crl *ca_crl,
                                               const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                               verify_hook_t f_vrfy, void *p_vrfy, mbedtls_x509_crt_restart_ctx *rs_ctx)
{
    verification_t run;
    begin(&run, &f_vrfy, &p_vrfy);
    return judged(__real_mbedtls_x509_crt_verify_restartable(crt, trust_ca, ca_crl, profile, cn, flags, f_vrfy, p_vrfy, rs_ctx), flags, &run);
}

#if defined(MBEDTLS_X509_TRUSTED_CERTIFICATE_CALLBACK)
int __real_mbedtls_x509_crt_verify_with_ca_cb(mbedtls_x509_crt *crt, mbedtls_x509_crt_ca_cb_t f_ca_cb, void *p_ca_cb,
                                              const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                              verify_hook_t f_vrfy, void *p_vrfy);

int __wrap_mbedtls_x509_crt_verify_with_ca_cb(mbedtls_x509_crt *crt, mbedtls_x509_crt_ca_cb_t f_ca_cb, void *p_ca_cb,
                                              const mbedtls_x509_crt_profile *profile, const char *cn, uint32_t *flags,
                                              verify_hook_t f_vrfy, void *p_vrfy)
{
    verification_t run;
    begin(&run, &f_vrfy, &p_vrfy);
    return judged(__real_mbedtls_x509_crt_verify_with_ca_cb(crt, f_ca_cb, p_ca_cb, profile, cn, flags, f_vrfy, p_vrfy), flags, &run);
}
#endif
