#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/nvs_flash/include/nvs_flash.h.
 *
 * There is no flash under this. What nvs_flash_init() does on a device -
 * find the partition, read its pages, decide whether the version on it is one
 * this build understands - has no host analogue, so the double models the
 * *answers*: initialised, or one of the two errors main.c and panel_config.c
 * both branch on. See plugin/host/README.md, "what the OS tier cannot see".
 */
#include "esp_partition.h"
#include "nvs.h"

esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
/* A read-only partition mounts where a read-write start found no free page; ESP_ERR_NVS_NEW_VERSION_FOUND refuses both. */
esp_err_t nvs_flash_init_partition_ptr(const esp_partition_t *partition);   // namecheck: ok ESP-IDF's signature
esp_err_t nvs_flash_deinit_partition(const char *partition_label);   // namecheck: ok ESP-IDF's signature
