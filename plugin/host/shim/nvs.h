#pragma once
/* @req PLG-21
 *
 * Non-volatile storage, in memory, starting empty.
 *
 * A plugin that keeps something across reboots - a pairing token, the MAC it
 * learned, which apps a TV has - reaches NVS directly rather than through the
 * `store` capability, so the harness has to stand in for it here rather than
 * in a fake. It behaves the way a panel that has never run this plugin
 * behaves: every get misses, and what a set puts back can be read in the same
 * process. Nothing survives the run, which is the point - each render starts
 * from a panel that knows nothing, and a plugin that only draws correctly
 * because of what a previous case left behind cannot hide here.
 *
 * What this cannot catch is the whole reason NVS is hard on the device: a
 * partition too small, a commit that never happened before a reset, a blob
 * that outgrew its entry. Those need the emulator.
 */
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifndef ESP_ERR_NVS_BASE
#define ESP_ERR_NVS_BASE         0x1100
#define ESP_ERR_NVS_NOT_FOUND    (ESP_ERR_NVS_BASE + 0x02)
#define ESP_ERR_NVS_INVALID_NAME (ESP_ERR_NVS_BASE + 0x04)
#define ESP_ERR_NVS_NOT_ENOUGH_SPACE (ESP_ERR_NVS_BASE + 0x0A)
#endif

typedef uint32_t nvs_handle_t;

typedef enum {
    NVS_READONLY = 0,
    NVS_READWRITE = 1,
} nvs_open_mode_t;

esp_err_t nvs_open(const char *namespace_name, nvs_open_mode_t open_mode,
                   nvs_handle_t *out_handle);
void      nvs_close(nvs_handle_t handle);
esp_err_t nvs_commit(nvs_handle_t handle);
esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key);

esp_err_t nvs_get_u16(nvs_handle_t handle, const char *key, uint16_t *out);
esp_err_t nvs_set_u16(nvs_handle_t handle, const char *key, uint16_t value);
esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *out);
esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value);
esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *len);
esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *len);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t len);

/* Empty every namespace, so one run's writes are not the next one's reads. */
void host_nvs_reset(void);
