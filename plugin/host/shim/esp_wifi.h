#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_wifi/include/esp_wifi.h, esp_wifi_types_generic.h
 * and esp_wifi_default.h - the eight calls panel_wifi.c makes, the two config
 * unions it fills, and the scan record it reads.
 *
 * There is no radio under this and there must not be an attempt to find one.
 * PLAB-16 says it in as many words: no nmcli, no iw, nothing under
 * /sys/class/net. A test that wanted a real radio would need a radio, and
 * this tier does not have one - so a scan answers a list a scenario wrote and
 * a join succeeds or fails because a scenario said so.
 */
#include <stdint.h>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"

#define ESP_ERR_WIFI_BASE          0x3000
#define ESP_ERR_WIFI_NOT_INIT      (ESP_ERR_WIFI_BASE + 1)
#define ESP_ERR_WIFI_NOT_STARTED   (ESP_ERR_WIFI_BASE + 2)
#define ESP_ERR_WIFI_NOT_STOPPED   (ESP_ERR_WIFI_BASE + 3)
#define ESP_ERR_WIFI_CONN          (ESP_ERR_WIFI_BASE + 13)
#define ESP_ERR_WIFI_SSID          (ESP_ERR_WIFI_BASE + 14)
#define ESP_ERR_WIFI_STATE         (ESP_ERR_WIFI_BASE + 7)

#define WIFI_INIT_CONFIG_DEFAULT() ((wifi_init_config_t) {.magic = 0x1F2F3F4F})

typedef struct { int magic; } wifi_init_config_t;

typedef enum { WIFI_MODE_NULL = 0, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA } wifi_mode_t;
typedef enum { WIFI_IF_STA = 0, WIFI_IF_AP } wifi_interface_t;

typedef enum {
    WIFI_AUTH_OPEN = 0,
    WIFI_AUTH_WEP,
    WIFI_AUTH_WPA_PSK,
    WIFI_AUTH_WPA2_PSK,
    WIFI_AUTH_WPA_WPA2_PSK,
    WIFI_AUTH_WPA3_PSK,
} wifi_auth_mode_t;

typedef struct {
    uint8_t          ssid[32];
    uint8_t          password[64];
    bool             bssid_set;   // namecheck: ok ESP-IDF's field
    uint8_t          bssid[6];    // namecheck: ok ESP-IDF's field
    uint8_t          channel;
    wifi_auth_mode_t threshold_authmode;
} wifi_sta_config_t;

typedef struct {
    uint8_t          ssid[32];
    uint8_t          password[64];
    uint8_t          ssid_len;
    uint8_t          channel;
    wifi_auth_mode_t authmode;
    uint8_t          ssid_hidden;
    uint8_t          max_connection;
} wifi_ap_config_t;

typedef union {
    wifi_ap_config_t  ap;
    wifi_sta_config_t sta;
} wifi_config_t;

typedef struct {
    const uint8_t *ssid;
    const uint8_t *bssid;
    uint8_t        channel;
    bool           show_hidden;
} wifi_scan_config_t;

typedef struct {
    uint8_t          bssid[6];
    uint8_t          ssid[33];
    uint8_t          primary;
    int8_t           rssi;
    wifi_auth_mode_t authmode;
} wifi_ap_record_t;

typedef enum {
    WIFI_EVENT_WIFI_READY = 0,
    WIFI_EVENT_SCAN_DONE,
    WIFI_EVENT_STA_START,
    WIFI_EVENT_STA_STOP,
    WIFI_EVENT_STA_CONNECTED,
    WIFI_EVENT_STA_DISCONNECTED,
} wifi_event_id_t;

extern esp_event_base_t WIFI_EVENT;

/* Why a station link dropped: the values ESP-IDF's esp_wifi_types.h gives. */
typedef enum {
    WIFI_REASON_MIC_FAILURE = 14,
    WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT = 15,
    WIFI_REASON_BEACON_TIMEOUT = 200,
    WIFI_REASON_NO_AP_FOUND = 201,
    WIFI_REASON_AUTH_FAIL = 202,
    WIFI_REASON_ASSOC_FAIL = 203,
    WIFI_REASON_HANDSHAKE_TIMEOUT = 204,
    WIFI_REASON_CONNECTION_FAIL = 205,
} wifi_err_reason_t;

typedef struct {
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t reason;
    int8_t  rssi;
} wifi_event_sta_disconnected_t;

esp_err_t esp_wifi_init(const wifi_init_config_t *config);
esp_err_t esp_wifi_set_mode(wifi_mode_t mode);
esp_err_t esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *conf);
esp_err_t esp_wifi_get_config(wifi_interface_t interface, wifi_config_t *config);
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *access_point);
esp_err_t esp_wifi_start(void);
esp_err_t esp_wifi_stop(void);
esp_err_t esp_wifi_deinit(void);
esp_err_t esp_wifi_connect(void);
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *config, bool block);
esp_err_t esp_wifi_scan_get_ap_records(uint16_t *number, wifi_ap_record_t *ap_records);
esp_err_t esp_wifi_scan_get_ap_num(uint16_t *number);
esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t *record);
esp_err_t esp_wifi_clear_ap_list(void);
