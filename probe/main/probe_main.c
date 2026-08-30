/*
 * Board probe.
 *
 * Vendor pages for these panels are thin and inconsistent, and the details
 * that matter — which ESP32 variant, how much PSRAM, which touch controller —
 * are exactly the ones that decode ambiguously from a SKU. So rather than
 * guess, flash this and let the board say what it is.
 *
 * Prints one JSON object per line over USB serial. The flashing page shows
 * the output directly, so identifying a board is: plug in, click flash, read.
 */
/* @req HW-2 */
#include <stdio.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif

/* Touch controllers used on cheap ESP32 panels, by I2C address. Finding one
 * pins down half the board in a single scan. */
static const struct { uint8_t addr; const char *chip; } KNOWN_I2C[] = {
    {0x38, "FT6236/FT5x06 (capacitive)"},
    {0x5D, "GT911 (capacitive)"},
    {0x14, "GT911 alt addr (capacitive)"},
    {0x15, "CST816/CST820 (capacitive)"},
    {0x1A, "CST226 (capacitive)"},
    {0x40, "NS2009 (resistive controller)"},
    {0x48, "TSC2007 (resistive controller)"},
    {0x51, "PCF8563 (RTC)"},
    {0x68, "DS3231/RTC"},
};

/* Pin pairs these boards commonly use for the touch I2C bus. */
static const struct { int sda, scl; } I2C_CANDIDATES[] = {
    {21, 22}, {19, 20}, {8, 9}, {17, 18}, {15, 16}, {6, 7}, {38, 39}, {33, 32},
};

static void scan_i2c(void)
{
    for (size_t p = 0; p < sizeof(I2C_CANDIDATES) / sizeof(I2C_CANDIDATES[0]); p++) {
        int sda = I2C_CANDIDATES[p].sda, scl = I2C_CANDIDATES[p].scl;

        i2c_master_bus_config_t cfg = {
            .i2c_port = -1,
            .sda_io_num = sda,
            .scl_io_num = scl,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        i2c_master_bus_handle_t bus;
        if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) {
            continue;                       /* pins not usable on this chip */
        }
        for (size_t k = 0; k < sizeof(KNOWN_I2C) / sizeof(KNOWN_I2C[0]); k++) {
            if (i2c_master_probe(bus, KNOWN_I2C[k].addr, 50) == ESP_OK) {
                printf("{\"t\":\"i2c\",\"sda\":%d,\"scl\":%d,\"addr\":\"0x%02X\","
                       "\"likely\":\"%s\"}\n",
                       sda, scl, KNOWN_I2C[k].addr, KNOWN_I2C[k].chip);
            }
        }
        i2c_del_master_bus(bus);
    }
}

void app_main(void)
{
    /* Give the host's serial console a moment to attach before the report. */
    vTaskDelay(pdMS_TO_TICKS(1500));

    esp_chip_info_t chip;
    esp_chip_info(&chip);

    const char *model = "unknown";
    switch (chip.model) {
        case CHIP_ESP32:   model = "ESP32";     break;
        case CHIP_ESP32S2: model = "ESP32-S2";  break;
        case CHIP_ESP32S3: model = "ESP32-S3";  break;
        case CHIP_ESP32C3: model = "ESP32-C3";  break;
        case CHIP_ESP32C6: model = "ESP32-C6";  break;
        case CHIP_ESP32H2: model = "ESP32-H2";  break;
        default: break;
    }

    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);

    size_t psram = 0;
#if CONFIG_SPIRAM
    psram = esp_psram_get_size();
#endif

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    printf("\n");
    printf("{\"t\":\"board\",\"chip\":\"%s\",\"rev\":%d,\"cores\":%d,"
           "\"flash_mb\":%.1f,\"psram_kb\":%u,\"free_heap_kb\":%u,"
           "\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\"}\n",
           model, chip.revision, chip.cores,
           flash_size / (1024.0 * 1024.0), (unsigned) (psram / 1024),
           (unsigned) (esp_get_free_heap_size() / 1024),
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    printf("{\"t\":\"scan\",\"note\":\"probing common touch I2C pin pairs\"}\n");
    scan_i2c();
    printf("{\"t\":\"done\",\"note\":\"paste this into the board definition\"}\n");

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
