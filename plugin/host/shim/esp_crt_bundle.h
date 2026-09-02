#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/mbedtls/esp_crt_bundle/include/esp_crt_bundle.h.
 *
 * panel_ota.c does one thing with this: it puts the function pointer in an
 * http client config, which is how OTA-3 says "verify the certificate". The
 * host has no bundle and verifies nothing. What the double can check - and
 * does - is that the OS attached it at all, because an OTA fetch configured
 * without it is an OTA fetch anybody on the path can answer.
 */
#include "esp_err.h"

esp_err_t esp_crt_bundle_attach(void *conf);
