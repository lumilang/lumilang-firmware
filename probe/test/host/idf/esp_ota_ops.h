/* Host stand-in for ESP-IDF's esp_ota_ops.h: the simulated board has no partition table. */
#pragma once
#include "idf_all.h"

typedef struct {
    uint32_t address;
} esp_partition_t;

typedef enum { ESP_PARTITION_TYPE_APP = 0 } esp_partition_type_t;
typedef enum { ESP_PARTITION_SUBTYPE_APP_OTA_0 = 0x10 } esp_partition_subtype_t;

static inline const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype,
                                                              const char *label)
{
    (void) type;
    (void) subtype;
    (void) label;
    return NULL;
}

static inline const esp_partition_t *esp_ota_get_running_partition(void) { return NULL; }
static inline esp_err_t esp_ota_set_boot_partition(const esp_partition_t *partition) { (void) partition; return ESP_FAIL; }
