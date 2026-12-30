/* @req HW-31
 *
 * An ST7701 scans nothing until its vendor init arrives over a 3-wire SPI
 * bus, separate from the RGB pixel bus. Bit-banged: 9-bit words at well under
 * the controller's limit, at boot and for a rare mirror, so no SPI host is spent on it.
 */
#include <string.h>
#include <strings.h>

#include "board_io_id.h"
#include "board_io_st7701.h"

/* Bank 0's 480-line display settings the Guition and the Seeed sequences share byte for byte. */
#define ST7701_BANK_0_480_LINES                                                                  \
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x10}, 0},                   /* bank 0 */                 \
    {0xC0, 2, {0x3B, 0x00}, 0},                                                                  \
    {0xC1, 2, {0x0D, 0x02}, 0},                                                                  \
    {0xC2, 2, {0x31, 0x05}, 0}

/* Bank 3, then the command set at 18 bits a pixel: the Guition and the Seeed sequences' common close. */
#define ST7701_BANK_3_THEN_PIXEL_FORMAT_18                                                       \
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x13}, 0},                   /* bank 3 */                 \
    {0xE5, 1, {0xE4}, 0},                                                                        \
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x00}, 0},                   /* command set */            \
    {0x3A, 1, {0x60}, 0}                                            /* COLMOD 18 bit */

/* Runs the Guition, Waveshare and Seeed sequences below share byte for byte. */
#define ST7701_GAMMA_THEN_BANK_1                                                                 \
    {0xB0, 16, {0x00, 0x11, 0x18, 0x0E, 0x11, 0x06, 0x07, 0x08,                                  \
                0x07, 0x22, 0x04, 0x12, 0x0F, 0xAA, 0x31, 0x18}, 0},                             \
    {0xB1, 16, {0x00, 0x11, 0x19, 0x0E, 0x12, 0x07, 0x08, 0x08,                                  \
                0x08, 0x22, 0x04, 0x11, 0x11, 0xA9, 0x32, 0x18}, 0},                             \
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x11}, 0},                   /* bank 1 */                 \
    {0xB0, 1, {0x60}, 0}
#define ST7701_POWER                                                                             \
    {0xB3, 1, {0x80}, 0}, {0xB5, 1, {0x49}, 0}, {0xB7, 1, {0x85}, 0}, {0xB8, 1, {0x21}, 0},     \
    {0xC1, 1, {0x78}, 0}
#define ST7701_GATE_TIMING                                                                       \
    {0xE0, 3, {0x00, 0x1B, 0x02}, 0},                                                            \
    {0xE1, 11, {0x08, 0xA0, 0x00, 0x00, 0x07, 0xA0, 0x00, 0x00, 0x00, 0x44, 0x44}, 0},          \
    {0xE2, 12, {0x11, 0x11, 0x44, 0x44, 0xED, 0xA0, 0x00, 0x00, 0xEC, 0xA0, 0x00, 0x00}, 0},    \
    {0xE3, 4, {0x00, 0x00, 0x11, 0x11}, 0},                                                      \
    {0xE4, 2, {0x44, 0x44}, 0},                                                                  \
    {0xE5, 16, {0x0A, 0xE9, 0xD8, 0xA0, 0x0C, 0xEB, 0xD8, 0xA0,                                  \
                0x0E, 0xED, 0xD8, 0xA0, 0x10, 0xEF, 0xD8, 0xA0}, 0},                             \
    {0xE6, 4, {0x00, 0x00, 0x11, 0x11}, 0},                                                      \
    {0xE7, 2, {0x44, 0x44}, 0},                                                                  \
    {0xE8, 16, {0x09, 0xE8, 0xD8, 0xA0, 0x0B, 0xEA, 0xD8, 0xA0,                                  \
                0x0D, 0xEC, 0xD8, 0xA0, 0x0F, 0xEE, 0xD8, 0xA0}, 0},                             \
    {0xEB, 7, {0x02, 0x00, 0xE4, 0xE4, 0x88, 0x00, 0x40}, 0},                                    \
    {0xEC, 2, {0x3C, 0x00}, 0},                                                                  \
    {0xED, 16, {0xAB, 0x89, 0x76, 0x54, 0x02, 0xFF, 0xFF, 0xFF,                                  \
                0xFF, 0xFF, 0xFF, 0x20, 0x45, 0x67, 0x98, 0xBA}, 0}

/* Guition ESP32-4848S040 (boards/esp32-4848s040c.yml). Arduino_GFX
 * st7701_type9_init_operations and esp32-smartdisplay's
 * st7701_vendor_specific_init_default carry this same sequence; the host test
 * holds a transcription of the first (BSD, NOTICE) to compare. Starts with SWRESET because
 * the board has no reset line. */
const st7701_op_t BOARD_IO_ST7701_INIT[] = {
    {0x01, 0, {0}, 120},                                            /* SWRESET */
    ST7701_BANK_0_480_LINES,
    {0xCD, 1, {0x00}, 0},
    ST7701_GAMMA_THEN_BANK_1,
    {0xB1, 1, {0x32}, 0},
    {0xB2, 1, {0x07}, 0},
    ST7701_POWER,
    {0xC2, 1, {0x78}, 0},
    ST7701_GATE_TIMING,
    ST7701_BANK_3_THEN_PIXEL_FORMAT_18,
    {0x11, 0, {0}, 120},                                            /* sleep out */
    {0x29, 0, {0}, 0},                                              /* display on */
};
const int BOARD_IO_ST7701_INIT_COUNT = (int) (sizeof(BOARD_IO_ST7701_INIT) / sizeof(BOARD_IO_ST7701_INIT[0]));

/* @req HW-89. Waveshare ESP32-S3-Touch-LCD-4B (the Smart 86 Box): what its BSP sends through esp_lcd_st7701 2.0.3,
 * which writes bank 0, MADCTL and COLMOD (esp_lcd_st7701_rgb.c lines 214-223) before the board's lcd_init_cmds
 * (waveshare/esp32_s3_touch_lcd_4b 2.0.0, esp32_s3_touch_lcd_4b.c lines 58-95, Apache-2.0). Unlike the Guition table:
 * other power settings, COLMOD 0x66 and display inversion on (0x21). */
static const st7701_op_t SMART_86_BOX[] = {
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x00}, 0},   /* esp_lcd_st7701's own three first */
    {0x36, 1, {0x00}, 0},
    {0x3A, 1, {0x60}, 0},
    {0x11, 0, {0}, 120},
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x10}, 0},
    {0xC0, 2, {0x3B, 0x00}, 0},
    {0xC1, 2, {0x0D, 0x02}, 0},
    {0xC2, 2, {0x21, 0x08}, 0},
    {0xCD, 1, {0x08}, 0},
    ST7701_GAMMA_THEN_BANK_1,
    {0xB1, 1, {0x30}, 0},
    {0xB2, 1, {0x87}, 0},
    ST7701_POWER,
    {0xC2, 1, {0x78}, 20},
    ST7701_GATE_TIMING,
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x00}, 0},
    {0x36, 1, {0x00}, 0},
    {0x3A, 1, {0x66}, 0},
    {0x21, 0, {0}, 120},
    {0x29, 0, {0}, 0},
};

#if BOARD_IO_ST7701_MIXED_BUS
/* @req HW-201. Seeed SenseCAP Indicator, GX panel: lcd_panel_st7701s_init (Seeed-Solution/SenseCAP_Indicator_ESP32 77edb8d2,
 * components/bsp/src/boards/lcd_panel_config.c lines 854-1133, Apache-2.0). No SWRESET: the expander pulses LCD_RESET. */
static const st7701_op_t SENSECAP_INDICATOR[] = {
    ST7701_BANK_0_480_LINES,
    {0xC7, 1, {0x04}, 0},
    {0xCD, 1, {0x08}, 0},
    ST7701_GAMMA_THEN_BANK_1,
    {0xB1, 1, {0x32}, 0},
    {0xB2, 1, {0x07}, 0},
    ST7701_POWER,
    {0xC2, 1, {0x78}, 20},
    ST7701_GATE_TIMING,
    {0x36, 1, {0x10}, 0},
    ST7701_BANK_3_THEN_PIXEL_FORMAT_18,
    {0x21, 0, {0}, 0},
    {0x11, 0, {0}, 120},
    {0x29, 0, {0}, 120},
};
#endif

static const struct {
    const char        *board;
    const st7701_op_t *steps;
    int                count;
    bool               blank_in_sleep;   /* @req HW-176: the board file's panel.sleep_display_off, held to it by test_board_io.py */
} SEQUENCES[] = {
    {"waveshare-esp32-s3-smart-86-box", SMART_86_BOX,
     (int) (sizeof SMART_86_BOX / sizeof SMART_86_BOX[0]), true},
#if BOARD_IO_ST7701_MIXED_BUS
    {"seeed_sensecap_indicator_d1", SENSECAP_INDICATOR,
     (int) (sizeof SENSECAP_INDICATOR / sizeof SENSECAP_INDICATOR[0]), false},
#endif
};

/* @req HW-176. LCD_CMD_DISPOFF and LCD_CMD_DISPON, as esp_lcd_st7701 2.0.3 sends them (esp_lcd_st7701_rgb.c, panel_st7701_disp_on_off). */
static const st7701_op_t DISPLAY_OFF = {0x28, 0, {0}, 0};
static const st7701_op_t DISPLAY_ON = {0x29, 0, {0}, 0};
const st7701_op_t *board_io_st7701_blank(const char *board, bool dark, int *count)
{
    for (size_t entry = 0; board && entry < sizeof SEQUENCES / sizeof SEQUENCES[0]; entry++) {
        if (SEQUENCES[entry].blank_in_sleep && board_io_id_equal(SEQUENCES[entry].board, board)) {
            *count = 1;
            return dark ? &DISPLAY_OFF : &DISPLAY_ON;
        }
    }
    return NULL;
}

const st7701_op_t *board_io_st7701_sequence(const char *board, int *count)
{
    for (size_t entry = 0; board && entry < sizeof SEQUENCES / sizeof SEQUENCES[0]; entry++) {
        if (board_io_id_equal(SEQUENCES[entry].board, board)) {
            *count = SEQUENCES[entry].count;
            return SEQUENCES[entry].steps;
        }
    }
    *count = BOARD_IO_ST7701_INIT_COUNT;
    return BOARD_IO_ST7701_INIT;
}

/* @req HW-31. esp_lcd_st7701 (esp-iot-solution@4962410c80 esp_lcd_st7701_rgb.c lines 73-79, 218-220) sends MADCTL with bit 3 for BGR;
 * both tables end in the command set, where MADCTL is addressed, so it goes last. */
static const st7701_op_t BGR_ORDER = {0x36, 1, {0x08}, 0};

int board_io_st7701_send_init(const st7701_port_t *port, const char *board, bool bgr)
{
    int count = 0;
    const st7701_op_t *steps = board_io_st7701_sequence(board, &count);
    board_io_st7701_send(port, steps, count);
    if (bgr) {
        board_io_st7701_send(port, &BGR_ORDER, 1);
    }
    return count + bgr;
}

bool board_io_st7701_mirror(const st7701_port_t *port, board_io_flip_t flip, bool bgr)
{
    if (flip.swap_xy) {
        return false;
    }
    const st7701_op_t steps[] = {
        {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x10}, 0},                          /* bank 0 */
        {0xC7, 1, {flip.mirror_x ? 0x04 : 0x00}, 0},                          /* SDIR: SS reverses the sources */
        {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x00}, 0},                          /* command set */
        {0x36, 1, {(uint8_t) ((flip.mirror_y ? 0x10 : 0) | (bgr ? 0x08 : 0))}, 0},   /* MADCTL: ML reverses the gates */
    };
    board_io_st7701_send(port, steps, (int) (sizeof steps / sizeof steps[0]));
    return true;
}

bool board_io_st7701_dark(const char *board, const st7701_port_t *port, const st7701_dark_t *hooks, bool dark)
{
    int count = 0;
    const st7701_op_t *step = board_io_st7701_blank(board, dark, &count);
    if (!step || !port) {
        return false;
    }
    hooks->draw(hooks->context, dark);
    hooks->frame_wait(hooks->context);
    board_io_st7701_send(port, step, count);
    hooks->backlight(hooks->context, !dark);
    return true;
}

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

void board_io_st7701_send(const st7701_port_t *port, const st7701_op_t *steps, int count)
{
    port->pin(port->ctx, 0, 1);
    port->pin(port->ctx, 1, 0);
    for (int index = 0; index < count; index++) {
        const st7701_op_t *step = &steps[index];
        port->pin(port->ctx, 0, 0);
        word9(port, false, step->cmd);
        for (int byte = 0; byte < step->n; byte++) {
            word9(port, true, step->d[byte]);
        }
        port->pin(port->ctx, 1, 0);
        port->pin(port->ctx, 0, 1);
        if (step->ms) {
            port->wait_ms(port->ctx, step->ms);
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

static int s_gpio_pins[3];
static const st7701_port_t GPIO_PORT = {.pin = esp_pin, .wait_ms = esp_wait, .ctx = s_gpio_pins};
static bool s_gpio_sent;

esp_err_t board_io_st7701_init(const int pins[3], const char *board, bool bgr)
{
    uint64_t mask = 0;
    for (int pin_index = 0; pin_index < 3; pin_index++) {
        if (pins[pin_index] < 0) {
            ESP_LOGE("st7701", "init pin %d is not set (cs %d sck %d sda %d)",
                     pin_index, pins[0], pins[1], pins[2]);
            return ESP_ERR_INVALID_ARG;
        }
        mask |= 1ULL << pins[pin_index];
    }
    gpio_config_t outputs = {.pin_bit_mask = mask, .mode = GPIO_MODE_OUTPUT};
    esp_err_t configured = gpio_config(&outputs);
    if (configured != ESP_OK) {
        return configured;
    }
    memcpy(s_gpio_pins, pins, sizeof s_gpio_pins);
    const int count = board_io_st7701_send_init(&GPIO_PORT, board, bgr);
    s_gpio_sent = true;
    (void) count;   /* read only by ESP_LOGI, which a host build drops */
    ESP_LOGI("st7701", "init sent: %d ops over cs %d sck %d sda %d", count, pins[0], pins[1], pins[2]);
    return ESP_OK;
}

const st7701_port_t *board_io_st7701_gpio_port(void)
{
    return s_gpio_sent ? &GPIO_PORT : NULL;
}
#endif
