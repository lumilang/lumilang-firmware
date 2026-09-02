#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_netif/include/esp_netif_sntp.h, reduced to the
 * one call ui_clock.c makes and the config macro it makes it with.
 *
 * The point of the double is the clock it does *not* move. ui_clock.c draws
 * `--:--:--` until tm_year reaches 120 and the wall time afterwards; with the
 * host's own clock underneath, every screenshot of the clock screen differs
 * from every other and the only assertion anybody can write is "it contains a
 * colon". So time here starts before 2020 and moves when a scenario moves it,
 * which is what makes ui_clock's output assertable at all.
 */
#include <stdbool.h>
#include <sys/time.h>
#include <stddef.h>

#include "esp_err.h"
#include "esp_netif.h"
/* As the IDF header does, and load-bearing for the same reason FreeRTOS.h
 * pulls in esp_system.h: ui_clock.c ends with setenv()/tzset() and includes
 * neither <stdlib.h> nor <time.h> for them - it gets both through this
 * chain. Left out, the file builds with an implicit declaration on both
 * sides of the seam and nobody finds out until a compiler makes that an
 * error. */
#include "freertos/FreeRTOS.h"

typedef void (*esp_sntp_time_cb_t)(struct timeval *tv);

#define ESP_NETIF_SNTP_MAX_SERVERS 1

typedef struct esp_sntp_config {
    bool                smooth_sync;
    bool                server_from_dhcp;
    bool                wait_for_sync;
    bool                start;
    esp_sntp_time_cb_t  sync_cb;
    bool                renew_servers_after_new_IP;
    ip_event_t          ip_event_to_renew;
    size_t              index_of_first_server;
    size_t              num_of_servers;
    const char         *servers[ESP_NETIF_SNTP_MAX_SERVERS];
} esp_sntp_config_t;

#define ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(servers_in_list, list_of_servers) { \
            .smooth_sync = false,                       \
            .server_from_dhcp = false,                  \
            .wait_for_sync = true,                      \
            .start = true,                              \
            .sync_cb = NULL,                            \
            .renew_servers_after_new_IP = false,        \
            .ip_event_to_renew = IP_EVENT_STA_GOT_IP,   \
            .index_of_first_server = 0,                 \
            .num_of_servers = (servers_in_list),        \
            .servers = list_of_servers,                 \
}

#define ESP_NETIF_SNTP_DEFAULT_CONFIG(server) \
            ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(1, {server})

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config);
