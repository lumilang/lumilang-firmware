#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_netif/include/esp_netif.h, esp_netif_ip_addr.h
 * and esp_netif_types.h - the three calls panel_wifi.c makes and the one
 * event payload it reads.
 *
 * IPSTR/IP2STR are here for the same reason the error numbers are IDF's: the
 * log line panel_wifi.c writes when it joins is asserted on, and a host
 * formatting an address differently would make that assertion about the shim.
 */
#include "esp_err.h"
#include "esp_event.h"

typedef struct esp_netif_obj esp_netif_t;

typedef struct { uint32_t addr; } esp_ip4_addr_t;

typedef struct {
    esp_ip4_addr_t ip;
    esp_ip4_addr_t netmask;
    esp_ip4_addr_t gw;
} esp_netif_ip_info_t;

typedef struct {
    int                 if_index;
    esp_netif_t        *esp_netif;
    bool                ip_changed;
    esp_netif_ip_info_t ip_info;
} ip_event_got_ip_t;

typedef enum {
    IP_EVENT_STA_GOT_IP = 0,
    IP_EVENT_STA_LOST_IP,
} ip_event_t;

extern esp_event_base_t IP_EVENT;

#define IPSTR "%d.%d.%d.%d"
#define esp_ip4_addr_get_byte(ipaddr, index) \
    (((const uint8_t *) &(ipaddr)->addr)[index])
#define esp_ip4_addr1_16(ipaddr) ((uint16_t) esp_ip4_addr_get_byte(ipaddr, 0))
#define esp_ip4_addr2_16(ipaddr) ((uint16_t) esp_ip4_addr_get_byte(ipaddr, 1))
#define esp_ip4_addr3_16(ipaddr) ((uint16_t) esp_ip4_addr_get_byte(ipaddr, 2))
#define esp_ip4_addr4_16(ipaddr) ((uint16_t) esp_ip4_addr_get_byte(ipaddr, 3))
#define IP2STR(ipaddr) esp_ip4_addr1_16(ipaddr), esp_ip4_addr2_16(ipaddr), \
                       esp_ip4_addr3_16(ipaddr), esp_ip4_addr4_16(ipaddr)

esp_err_t    esp_netif_init(void);
esp_netif_t *esp_netif_create_default_wifi_ap(void);
esp_netif_t *esp_netif_create_default_wifi_sta(void);
