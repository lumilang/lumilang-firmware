#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * Copied from components/esp_hw_support/include/esp_chip_info.h.
 *
 * panel_setup.c turns the model into a string for the flashing page. There is
 * no silicon here, so the model is a scenario's answer; the honest default is
 * a chip nobody claimed, which is why the double reports CHIP_ESP32 only when
 * a scenario says so and 0 - which maps to "unknown" in panel_setup.c's own
 * table - otherwise.
 */
#include <stdint.h>

typedef enum {
    CHIP_ESP32   = 1,
    CHIP_ESP32S2 = 2,
    CHIP_ESP32C3 = 5,
    CHIP_ESP32S3 = 9,
} esp_chip_model_t;

typedef struct {
    esp_chip_model_t model;
    uint32_t         features;
    uint16_t         revision;
    uint8_t          cores;
} esp_chip_info_t;

void esp_chip_info(esp_chip_info_t *out_info);
