/* Host stand-in for ESP-IDF's esp_ota_ops.h: the simulated board has no partition table; SIM_PANEL_BESIDE puts a panel in ota_0. */
#pragma once
#include "idf_all.h"
#include "esp_app_desc.h"

typedef struct {
    uint32_t address;
} esp_partition_t;

/* esp_app_format.h's two headers in front of an app description, by their sizes alone. */
typedef struct { unsigned char bytes[24]; } esp_image_header_t;
typedef struct { unsigned char bytes[8]; } esp_image_segment_header_t;
#define ESP_APP_DESC_MAGIC_WORD 0xABCD5432

typedef enum { ESP_PARTITION_TYPE_APP = 0 } esp_partition_type_t;
typedef enum { ESP_PARTITION_SUBTYPE_APP_OTA_0 = 0x10 } esp_partition_subtype_t;

static inline const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype,
                                                              const char *label)
{
    (void) type;
    (void) subtype;
    (void) label;
    static const esp_partition_t PANEL = {.address = 0x20000};
    return getenv("SIM_PANEL_BESIDE") ? &PANEL : NULL;
}

static inline const esp_partition_t *esp_ota_get_running_partition(void) { return NULL; }
static inline esp_err_t esp_partition_read(const esp_partition_t *partition, size_t offset, void *out, size_t size)
{
    (void) partition;
    (void) offset;
    (void) out;
    (void) size;
    return ESP_FAIL;
}
static inline esp_err_t esp_ota_set_boot_partition(const esp_partition_t *partition) { return partition ? ESP_OK : ESP_FAIL; }
