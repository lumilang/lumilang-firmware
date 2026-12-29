#pragma once
/* @req SEC-65. A certificate's dates are judged by the panel's clock once it is known (mbedTLS's own check, on in the sdkconfig); until
 * then, and before 2026-01-01, a certificate is taken on its chain and name as ever, and nothing waits for the clock. */
#include <stdbool.h>
#include <time.h>

#include "esp_err.h"

/* The clock when it is one to judge dates by: answered by NTP or the server, and not before PANEL_TIME_FLOOR. */
bool tls_dates_clock_known(time_t *now);

/* Every esp_crt_bundle_attach of the image goes here (the linker's --wrap, panel/main/CMakeLists.txt): the bundle's attach, then
 * its verify hook with the dates judged as above. A connection that replaces the hook after it (a pinned certificate, a guest's
 * first exchange) judges no date: the pin or the exchange is what it trusts. */
esp_err_t __wrap_esp_crt_bundle_attach(void *config);

/* Which date flag (MBEDTLS_X509_BADCERT_EXPIRED or _FUTURE) the last handshake's verdict held, 0 if none: esp-tls does not hand
 * it on through the MQTT client, and the screen says which of the two. Read and cleared by whoever reports the refusal (a weak reference
 * there), and only within three seconds of the verdict, so another connection's refusal is not taken for its own. */
int tls_dates_last_flags(void);

/* The bundle's attach with every date flag dropped, whatever the clock: a firmware image is signed, and a clock that is wrong
 * or not set must never keep one out. */
esp_err_t tls_dates_undated(void *config);
