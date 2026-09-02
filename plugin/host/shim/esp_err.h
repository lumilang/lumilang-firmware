#pragma once
/* @req PLG-21
 *
 * esp_err_t, on a host that has no ESP-IDF.
 *
 * The numbers are IDF's numbers, not fresh ones. A plugin that returns
 * ESP_ERR_INVALID_SIZE and a test that asserts 0x104 have to agree with the
 * firmware or the test is checking the harness rather than the plugin.
 * Copied from components/esp_common/include/esp_err.h; plugin/host/harness.py
 * `doctor` re-reads that file and refuses if these have drifted.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;

#define ESP_OK                      0
#define ESP_FAIL                    -1

#define ESP_ERR_NO_MEM              0x101
#define ESP_ERR_INVALID_ARG         0x102
#define ESP_ERR_INVALID_STATE       0x103
#define ESP_ERR_INVALID_SIZE        0x104
#define ESP_ERR_NOT_FOUND           0x105
#define ESP_ERR_NOT_SUPPORTED       0x106
#define ESP_ERR_TIMEOUT             0x107
#define ESP_ERR_INVALID_RESPONSE    0x108
#define ESP_ERR_INVALID_CRC         0x109
#define ESP_ERR_INVALID_VERSION     0x10A
#define ESP_ERR_INVALID_MAC         0x10B
#define ESP_ERR_NOT_FINISHED        0x10C
#define ESP_ERR_NOT_ALLOWED         0x10D

const char *esp_err_to_name(esp_err_t code);

/* @req PLG-30
 *
 * ESP_ERROR_CHECK, which on a device aborts and reboots.
 *
 * panel/main uses it for the calls whose failure it has no answer for -
 * esp_netif_init(), esp_wifi_init(), the NVS bring-up. Making it abort here
 * too is the faithful thing: a harness that logged and carried on would run
 * the lines after a failure that on hardware are unreachable, and the first
 * person to trust that would be trusting a program that does not exist. The
 * message names the file and line, because a harness that aborts without
 * saying where is worse than one that hangs.
 */
void host_error_check_failed(esp_err_t rc, const char *expr,
                             const char *file, int line);

#define ESP_ERROR_CHECK(x)                                              \
    do {                                                                \
        esp_err_t rc_ = (x);                                            \
        if (rc_ != ESP_OK) {                                            \
            host_error_check_failed(rc_, #x, __FILE__, __LINE__);       \
        }                                                               \
    } while (0)
