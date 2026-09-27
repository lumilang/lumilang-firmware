#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_https_ota/include/esp_https_ota.h.
 *
 * ESP_ERR_HTTPS_OTA_IN_PROGRESS is 0x9001 here because it is 0x9001 there:
 * install() loops `while (esp_https_ota_perform(h) == ESP_ERR_HTTPS_OTA_IN_PROGRESS)`
 * and a double answering a number of its own would either skip the loop or
 * never leave it.
 *
 * Nothing is downloaded and no app slot is written. What runs on this tier is
 * the decision code around the download - which the issue that asked for it
 * said in as many words - and the progress arithmetic, which is the part with
 * a division by a size that can be zero in it.
 */
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_http_client.h"

#define ESP_ERR_HTTPS_OTA_BASE        (0x9000)
#define ESP_ERR_HTTPS_OTA_IN_PROGRESS (ESP_ERR_HTTPS_OTA_BASE + 1)

typedef void *esp_https_ota_handle_t;

typedef struct {
    const esp_http_client_config_t *http_config;
} esp_https_ota_config_t;

esp_err_t esp_https_ota_begin(const esp_https_ota_config_t *ota_config,
                              esp_https_ota_handle_t *handle);
esp_err_t esp_https_ota_perform(esp_https_ota_handle_t https_ota_handle);
bool      esp_https_ota_is_complete_data_received(esp_https_ota_handle_t https_ota_handle);
esp_err_t esp_https_ota_finish(esp_https_ota_handle_t https_ota_handle);
esp_err_t esp_https_ota_abort(esp_https_ota_handle_t https_ota_handle);
int       esp_https_ota_get_image_len_read(esp_https_ota_handle_t https_ota_handle);
int       esp_https_ota_get_image_size(esp_https_ota_handle_t https_ota_handle);
esp_err_t esp_https_ota_get_img_desc(esp_https_ota_handle_t https_ota_handle,
                                     esp_app_desc_t *new_app_info);
