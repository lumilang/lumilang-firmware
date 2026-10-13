/* @req HW-31
 *
 * An ST7701 scans nothing until its vendor init arrives over a 3-wire SPI
 * bus, separate from the RGB pixel bus. Bit-banged: 9-bit words at well under
 * the controller's limit, once per boot, so no SPI host is spent on it.
 */
#include <string.h>
#include <strings.h>

#include "board_io_st7701.h"

/* Guition ESP32-4848S040 (boards/esp32-4848s040c.yml). Arduino_GFX
 * st7701_type9_init_operations and esp32-smartdisplay's
 * st7701_vendor_specific_init_default carry this same sequence; the host test
 * holds a transcription of the first to compare. Starts with SWRESET because
 * the board has no reset line. */
const st7701_op_t BOARD_IO_ST7701_INIT[] = {
    {0x01, 0, {0}, 120},                                            /* SWRESET */
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x10}, 0},                   /* bank 0 */
    {0xC0, 2, {0x3B, 0x00}, 0},
    {0xC1, 2, {0x0D, 0x02}, 0},
    {0xC2, 2, {0x31, 0x05}, 0},
    {0xCD, 1, {0x00}, 0},
    {0xB0, 16, {0x00, 0x11, 0x18, 0x0E, 0x11, 0x06, 0x07, 0x08,
                0x07, 0x22, 0x04, 0x12, 0x0F, 0xAA, 0x31, 0x18}, 0},
    {0xB1, 16, {0x00, 0x11, 0x19, 0x0E, 0x12, 0x07, 0x08, 0x08,
                0x08, 0x22, 0x04, 0x11, 0x11, 0xA9, 0x32, 0x18}, 0},
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x11}, 0},                   /* bank 1 */
    {0xB0, 1, {0x60}, 0},
    {0xB1, 1, {0x32}, 0},
    {0xB2, 1, {0x07}, 0},
    {0xB3, 1, {0x80}, 0},
    {0xB5, 1, {0x49}, 0},
    {0xB7, 1, {0x85}, 0},
    {0xB8, 1, {0x21}, 0},
    {0xC1, 1, {0x78}, 0},
    {0xC2, 1, {0x78}, 0},
    {0xE0, 3, {0x00, 0x1B, 0x02}, 0},
    {0xE1, 11, {0x08, 0xA0, 0x00, 0x00, 0x07, 0xA0, 0x00, 0x00, 0x00, 0x44, 0x44}, 0},
    {0xE2, 12, {0x11, 0x11, 0x44, 0x44, 0xED, 0xA0, 0x00, 0x00, 0xEC, 0xA0, 0x00, 0x00}, 0},
    {0xE3, 4, {0x00, 0x00, 0x11, 0x11}, 0},
    {0xE4, 2, {0x44, 0x44}, 0},
    {0xE5, 16, {0x0A, 0xE9, 0xD8, 0xA0, 0x0C, 0xEB, 0xD8, 0xA0,
                0x0E, 0xED, 0xD8, 0xA0, 0x10, 0xEF, 0xD8, 0xA0}, 0},
    {0xE6, 4, {0x00, 0x00, 0x11, 0x11}, 0},
    {0xE7, 2, {0x44, 0x44}, 0},
    {0xE8, 16, {0x09, 0xE8, 0xD8, 0xA0, 0x0B, 0xEA, 0xD8, 0xA0,
                0x0D, 0xEC, 0xD8, 0xA0, 0x0F, 0xEE, 0xD8, 0xA0}, 0},
    {0xEB, 7, {0x02, 0x00, 0xE4, 0xE4, 0x88, 0x00, 0x40}, 0},
    {0xEC, 2, {0x3C, 0x00}, 0},
    {0xED, 16, {0xAB, 0x89, 0x76, 0x54, 0x02, 0xFF, 0xFF, 0xFF,
                0xFF, 0xFF, 0xFF, 0x20, 0x45, 0x67, 0x98, 0xBA}, 0},
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x13}, 0},                   /* bank 3 */
    {0xE5, 1, {0xE4}, 0},
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x00}, 0},                   /* command set */
    {0x3A, 1, {0x60}, 0},                                           /* COLMOD 18 bit */
    {0x11, 0, {0}, 120},                                            /* sleep out */
    {0x29, 0, {0}, 0},                                              /* display on */
};
const int BOARD_IO_ST7701_INIT_COUNT = (int) (sizeof(BOARD_IO_ST7701_INIT) / sizeof(BOARD_IO_ST7701_INIT[0]));

bool board_io_st7701_wants(const char *controller)
{
    return controller && strncasecmp(controller, "ST7701", 6) == 0;
}

static void word9(const st7701_port_t *p, bool data, uint8_t v)
{
    for (int bit = 8; bit >= 0; bit--) {
        int level = bit == 8 ? data : (v >> bit) & 1;
        p->pin(p->ctx, 1, 0);
        p->pin(p->ctx, 2, level);
        p->pin(p->ctx, 1, 1);
    }
}

void board_io_st7701_send(const st7701_port_t *p)
{
    p->pin(p->ctx, 0, 1);
    p->pin(p->ctx, 1, 0);
    for (int i = 0; i < BOARD_IO_ST7701_INIT_COUNT; i++) {
        const st7701_op_t *op = &BOARD_IO_ST7701_INIT[i];
        p->pin(p->ctx, 0, 0);
        word9(p, false, op->cmd);
        for (int k = 0; k < op->n; k++) {
            word9(p, true, op->d[k]);
        }
        p->pin(p->ctx, 1, 0);
        p->pin(p->ctx, 0, 1);
        if (op->ms) {
            p->wait_ms(p->ctx, op->ms);
        }
    }
}

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void esp_pin(void *ctx, int which, int level)
{
    gpio_set_level(((const int *) ctx)[which], level);
    esp_rom_delay_us(1);
}

static void esp_wait(void *ctx, int ms)
{
    (void) ctx;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

esp_err_t board_io_st7701_init(const int pins[3])
{
    uint64_t mask = 0;
    for (int i = 0; i < 3; i++) {
        if (pins[i] < 0) {
            ESP_LOGE("st7701", "init pin %d is not set (cs %d sck %d sda %d)",
                     i, pins[0], pins[1], pins[2]);
            return ESP_ERR_INVALID_ARG;
        }
        mask |= 1ULL << pins[i];
    }
    gpio_config_t g = {.pin_bit_mask = mask, .mode = GPIO_MODE_OUTPUT};
    esp_err_t err = gpio_config(&g);
    if (err != ESP_OK) {
        return err;
    }
    st7701_port_t port = {.pin = esp_pin, .wait_ms = esp_wait, .ctx = (void *) pins};
    board_io_st7701_send(&port);
    ESP_LOGI("st7701", "init sent: %d ops over cs %d sck %d sda %d",
             BOARD_IO_ST7701_INIT_COUNT, pins[0], pins[1], pins[2]);
    return ESP_OK;
}
#endif
