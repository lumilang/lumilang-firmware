#pragma once
/* @req PLG-21
 * @req PLG-30 */
#include <stddef.h>

#include "esp_err.h"

/* A device restart. Several paths in panel/main end in one, and every caller
 * was written against the property that the code after it does not run - so
 * the double records the fact and ends the calling task rather than
 * returning. plugin/host/platform/fake_platform_reset.c is where and why. */
void esp_restart(void);

/* PLG-60 wants a before/after delta around cap_wasm_open() on the device; a
 * host has no module's linear memory to allocate, so there is no real number
 * to take a delta of. plugin/host/core/host_shim.c answers a fixed constant
 * - enough for a wasm-hosted plugin's own diagnostic line to link and run on
 * a host test; a delta anyone means to read is taken on the device or QEMU,
 * never here. */
size_t esp_get_free_heap_size(void);

/* @mirrors esp_system.h: what the control channel's HEALTH reads. A host
 * process has no reset cause and no heap low-water mark worth inventing. */
typedef enum {
    ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC,
    ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_WDT, ESP_RST_DEEPSLEEP,
    ESP_RST_BROWNOUT, ESP_RST_SDIO,
} esp_reset_reason_t;
esp_reset_reason_t esp_reset_reason(void);
size_t esp_get_minimum_free_heap_size(void);
