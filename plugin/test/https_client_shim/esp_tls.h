#pragma once
/* What cap_https.c reads of esp-tls after a failed open, for test_cap_https_no_answer.c. */
#include "esp_err.h"

#define ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME 0x8001
#define ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT      0x8006

typedef struct {
    esp_err_t last_error;
    int       esp_tls_error_code;
    int       esp_tls_flags;
} esp_tls_last_error_t;
