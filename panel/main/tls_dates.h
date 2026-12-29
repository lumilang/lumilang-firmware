#pragma once
/* @req SEC-64
 *
 * Whether a certificate's dates are judged by the panel's clock, and when that clock is one to judge by.
 *
 * mbedTLS compares a certificate's dates with time() when CONFIG_MBEDTLS_HAVE_TIME_DATE is set (panel/sdkconfig.defaults),
 * and a panel does not always know the time: it starts with none, and a network with no route out may never give it one.
 * So the dates are judged only once the clock is known (panel_time_now(), and not before 2026-01-01); until then a
 * certificate is accepted on its chain and its name as it always was, and nothing waits for the clock. */
#include <stdbool.h>
#include <time.h>

#include "esp_err.h"

/* The clock when it is one to judge dates by: answered by NTP, the server or the clock chip, and not before PANEL_TIME_FLOOR. */
bool tls_dates_clock_known(time_t *now);

/* Every esp_crt_bundle_attach of the image goes here (the linker's --wrap, panel/main/CMakeLists.txt): the bundle's attach, then
 * its verify hook with the dates judged as above. A connection that replaces the hook after it (a pinned certificate, a guest's
 * first exchange) judges no date: the pin or the exchange is what it trusts. */
esp_err_t __wrap_esp_crt_bundle_attach(void *config);

/* The bundle's own attach, dates not judged: a firmware image is signed, and a clock that is wrong must never keep one out. */
esp_err_t tls_dates_undated(void *config);
