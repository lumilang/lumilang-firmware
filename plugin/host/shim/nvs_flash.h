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
#include "nvs.h"

esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
