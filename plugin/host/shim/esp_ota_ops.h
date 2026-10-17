#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Probation and rollback, without a slot pair.
 *
 * Copied from components/app_update/include/esp_ota_ops.h and the state enum
 * from components/bootloader_support/include/esp_flash_partitions.h. Three
 * calls, because three is what panel_ota_confirm() uses: which partition is
 * running, what state it is in, and cancel the rollback.
 *
 * There is no flash here and no bootloader, so what the double models is the
 * *state machine* the bootloader would have left behind - OTA-4's question,
 * "is this image on probation, and did anything confirm it" - and nothing
 * about writing an app slot. See plugin/host/README.md.
 */
#include "esp_app_desc.h"
#include "esp_err.h"

typedef enum {
    ESP_OTA_IMG_NEW            = 0x0U,
    ESP_OTA_IMG_PENDING_VERIFY = 0x1U,
    ESP_OTA_IMG_VALID          = 0x2U,
    ESP_OTA_IMG_INVALID        = 0x3U,
    ESP_OTA_IMG_ABORTED        = 0x4U,
    ESP_OTA_IMG_UNDEFINED      = 0xFFFFFFFFU,
} esp_ota_img_states_t;

#define ESP_ERR_OTA_BASE            0x1500
#define ESP_ERR_OTA_VALIDATE_FAILED (ESP_ERR_OTA_BASE + 0x03)

/* The OS reads none of its fields; it only passes the pointer straight back
 * to esp_ota_get_state_partition(). An opaque handle is therefore the honest
 * shape, and a wider one would invite the OS to read a partition table that
 * does not exist here. */
typedef struct esp_partition_t esp_partition_t;

const esp_partition_t *esp_ota_get_running_partition(void);
esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition,
                                      esp_ota_img_states_t *ota_state);
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void);
const esp_partition_t *esp_ota_get_last_invalid_partition(void);
esp_err_t esp_ota_get_partition_description(const esp_partition_t *partition, esp_app_desc_t *app_desc);
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void);
