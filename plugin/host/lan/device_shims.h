#pragma once
/* @req PLG-186 - what the sources compiled with ESP_PLATFORM for `harness.py lan` need of ESP-IDF, real threads
 * included: the HTTP server's thread runs beside the UI's, so a lock here is a pthread lock, not the baton's count. */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

SemaphoreHandle_t lan_lock_create(unsigned most, unsigned first);
BaseType_t        lan_lock_take(SemaphoreHandle_t lock, TickType_t wait);
BaseType_t        lan_lock_give(SemaphoreHandle_t lock);
void              lan_lock_delete(SemaphoreHandle_t lock);
#define xSemaphoreCreateMutex()              lan_lock_create(1, 1)
#define xSemaphoreCreateCounting(most, first) lan_lock_create(most, first)
#define xSemaphoreTake lan_lock_take
#define xSemaphoreGive lan_lock_give
#define vSemaphoreDelete lan_lock_delete

/* No low-water mark on this heap: the unpacking line then prints -1. */
static inline esp_err_t heap_caps_monitor_local_minimum_free_size_start(void) { return ESP_FAIL; }
static inline void      heap_caps_monitor_local_minimum_free_size_stop(void) {}

esp_netif_t *esp_netif_get_default_netif(void);
esp_err_t    esp_netif_get_ip_info(esp_netif_t *interface, esp_netif_ip_info_t *info);

/* The page's port on this machine: $LAN_PORT, 80 needs root and a real network. */
#ifdef LAN_PAGE_PORT
#include "esp_http_server.h"
static inline esp_err_t lan_httpd_start(httpd_handle_t *handle, httpd_config_t *config)
{
    const char *port = getenv("LAN_PORT");
    if (port) {
        config->server_port = (uint16_t) atoi(port);
        config->ctrl_port = (uint16_t) (config->server_port + 1);
    }
    return httpd_start(handle, config);
}
#define httpd_start lan_httpd_start
#endif
