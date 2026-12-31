#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_hw_support/include/esp_mac.h.
 *
 * The MAC is the board's identity in two places that matter: the access
 * point's SSID (`panel-setup-XXXX`) and WEB-3's addressed configuration,
 * which panel_setup.c refuses when it names a different board. Both are
 * assertable only if the host's MAC is a number a scenario chose rather than
 * a number this machine happens to have - and reading the host's own is
 * exactly the thing PLAB-16 forbids.
 */
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    ESP_MAC_WIFI_STA,
    ESP_MAC_WIFI_SOFTAP,
    ESP_MAC_BT,
    ESP_MAC_ETH,
    ESP_MAC_IEEE802154,
    ESP_MAC_BASE,
    ESP_MAC_EFUSE_FACTORY,
} esp_mac_type_t;

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type);
