/* @req SEC-65 */
#include "tls_dates.h"

#include "esp_log.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "panel_time.h"

static const char *TAG = "tls.dates";

/* esp_crt_bundle.c's: the chain against the bundle's authorities, and the one verify hook of a connection that uses it. */
esp_err_t __real_esp_crt_bundle_attach(void *config);
int esp_crt_verify_callback(void *buffer, mbedtls_x509_crt *certificate, int depth, uint32_t *flags);

#define DATE_FLAGS (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE)

bool tls_dates_clock_known(time_t *now)
{
    time_t seconds;
    if (!panel_time_now(&seconds) || seconds < PANEL_TIME_FLOOR) return false;
    if (now) *now = seconds;
    return true;
}

/* Before the bundle's own hook, which stops at the first flag it does not know how to excuse. */
static int judged(void *context, mbedtls_x509_crt *certificate, int depth, uint32_t *flags)
{
    time_t now = 0;
    if (!tls_dates_clock_known(&now)) {
        *flags &= ~DATE_FLAGS;
    }
    int result = esp_crt_verify_callback(context, certificate, depth, flags);
    if (*flags & DATE_FLAGS) {
        ESP_LOGW(TAG, "a certificate of the chain (depth %d) is outside its dates by the clock, %lld", depth, (long long) now);
    }
    return result;
}

esp_err_t __wrap_esp_crt_bundle_attach(void *config)
{
    esp_err_t attached = __real_esp_crt_bundle_attach(config);
    if (attached == ESP_OK && config) {
        mbedtls_ssl_conf_verify(config, judged, NULL);
    }
    return attached;
}

esp_err_t tls_dates_undated(void *config)
{
    return __real_esp_crt_bundle_attach(config);
}
