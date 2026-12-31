#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_NVS_NOT_ENOUGH_SPACE 0x1105
typedef int nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
esp_err_t nvs_open(const char *space, nvs_open_mode_t mode, nvs_handle_t *out);
esp_err_t nvs_get_blob(nvs_handle_t store, const char *key, void *out, size_t *length);
esp_err_t nvs_set_blob(nvs_handle_t store, const char *key, const void *value, size_t length);
esp_err_t nvs_get_u8(nvs_handle_t store, const char *key, uint8_t *out);
esp_err_t nvs_set_u8(nvs_handle_t store, const char *key, uint8_t value);
esp_err_t nvs_erase_key(nvs_handle_t store, const char *key);
esp_err_t nvs_erase_all(nvs_handle_t store);
esp_err_t nvs_commit(nvs_handle_t store);
void nvs_close(nvs_handle_t store);
