/* @req HW-165 @req HW-168. An esp_lcd panel for a controller on the MIPI DCS command set (window 2A/2B/2C, invert 20/21, display 28/29, MADCTL 36) or the
 * SSD1351's (15/75/5C, A6/A7, AE/AF, remap A0), 16 bits a pixel, whose init is a table. The table goes out byte for byte; orientation and colour order start from the MADCTL it ends on, so the first picture is
 * the vendor's own rotation 0, and mirror, swap and bgr only move bits from there. */
#include "dcs_panel.h"

#include <stdint.h>
#include <stdlib.h>

#include "sdkconfig.h"

#include "board_io_steps.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { RESET_LOW_MS = 20, RESET_SETTLE_MS = 120 };

/* One controller family's commands: the window takes 16-bit bounds, or 8-bit ones where `byte_window`. */
typedef struct {
    uint8_t column, row, write, invert_off, invert_on, display_off, display_on, orient;
    uint8_t bit_bgr, bit_mirror_x, bit_mirror_y, bit_swap;
    bool    byte_window;
} dialect_t;

static const dialect_t DIALECTS[] = {
    [DCS_DIALECT_MIPI] = {.column = 0x2A, .row = 0x2B, .write = 0x2C, .invert_off = 0x20, .invert_on = 0x21, .display_off = 0x28, .display_on = 0x29,
                          .orient = 0x36, .bit_bgr = 0x08, .bit_mirror_x = 0x40, .bit_mirror_y = 0x80, .bit_swap = 0x20},
    [DCS_DIALECT_SSD1351] = {.column = 0x15, .row = 0x75, .write = 0x5C, .invert_off = 0xA6, .invert_on = 0xA7, .display_off = 0xAE, .display_on = 0xAF,
                             .orient = 0xA0, .bit_bgr = 0x04, .bit_mirror_x = 0x02, .bit_mirror_y = 0x10, .bit_swap = 0x01, .byte_window = true},
};

typedef struct {
    esp_lcd_panel_t               base;
    esp_lcd_panel_io_handle_t     io;
    const dialect_t              *dialect;
    int                           reset_gpio;
    bool                          bgr, mirror_x, mirror_y, swap_xy;
#if CONFIG_BOARD_IO_INIT_TABLE
    bool                          quad, reset_high;
    dcs_piece_t                   piece;
#endif
    uint8_t                       madctl_base;   /* what the table's last orientation command wrote, else 0 */
    int                           gap_x, gap_y;
    const uint8_t                *init;
    size_t                        init_size;
} dcs_t;

static void pause_ms(unsigned milliseconds)
{
    if (milliseconds) {
        vTaskDelay(pdMS_TO_TICKS(milliseconds) ? pdMS_TO_TICKS(milliseconds) : 1);
    }
}

/* The base with the colour order and axes applied: mirror and swap flip the bits the vendor's rotation 0 sets. */
static uint8_t madctl_value(const dcs_t *panel)
{
    uint8_t value = panel->madctl_base;
    value ^= panel->bgr ? panel->dialect->bit_bgr : 0;
    value ^= panel->mirror_x ? panel->dialect->bit_mirror_x : 0;
    value ^= panel->mirror_y ? panel->dialect->bit_mirror_y : 0;
    value ^= panel->swap_xy ? panel->dialect->bit_swap : 0;
    return value;
}

/* @req HW-288. On QSPI a command is the frame's 32 bits: the opcode (0x02 parameters, 0x32 pixels on four lines), then the command in
 * the address. */
static esp_err_t send(const dcs_t *panel, int command, const void *data, size_t length)
{
#if CONFIG_BOARD_IO_INIT_TABLE
    command = panel->quad ? (int) (0x02u << 24 | (unsigned) command << 8) : command;
#endif
    return esp_lcd_panel_io_tx_param(panel->io, command, data, length);
}

static esp_err_t send_pixels(const dcs_t *panel, const void *pixels, size_t bytes)
{
    int command = panel->dialect->write;
#if CONFIG_BOARD_IO_INIT_TABLE
    command = panel->quad ? (int) (0x32u << 24 | (unsigned) command << 8) : command;
#endif
    return esp_lcd_panel_io_tx_color(panel->io, command, pixels, bytes);
}

static esp_err_t send_madctl(const dcs_t *panel)
{
    uint8_t value = madctl_value(panel);
    return send(panel, panel->dialect->orient, &value, 1);
}

#if CONFIG_BOARD_IO_INIT_TABLE
void dcs_panel_reset_pulse(int pin, bool active_high)
{
    gpio_set_level(pin, active_high);
    pause_ms(RESET_LOW_MS);
    gpio_set_level(pin, !active_high);
    pause_ms(RESET_SETTLE_MS);
}
#endif

static esp_err_t dcs_reset(esp_lcd_panel_t *panel)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    if (dcs->reset_gpio >= 0) {
#if CONFIG_BOARD_IO_INIT_TABLE
        dcs_panel_reset_pulse(dcs->reset_gpio, dcs->reset_high);
#else
        gpio_set_level(dcs->reset_gpio, 0);
        pause_ms(RESET_LOW_MS);
        gpio_set_level(dcs->reset_gpio, 1);
        pause_ms(RESET_SETTLE_MS);
#endif
    }
    return ESP_OK;
}

static esp_err_t send_steps(dcs_t *dcs, const uint8_t *steps, size_t size)
{
    for (const uint8_t *at = steps; at < steps + size;) {
        board_io_step_t step;
        at = board_io_step_read(at, &step);
        esp_err_t sent = send(dcs, step.command, step.data, step.length);
        if (sent != ESP_OK) {
            return sent;
        }
        if (step.command == dcs->dialect->orient && step.length == 1) {
            dcs->madctl_base = step.data[0];
        }
        pause_ms(step.pause_ms);
    }
    return ESP_OK;
}

static esp_err_t dcs_init(esp_lcd_panel_t *panel)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    esp_err_t sent = send_steps(dcs, dcs->init, dcs->init_size);
#if CONFIG_BOARD_IO_INIT_TABLE
    uint8_t piece[BOARD_IO_PIECE_BYTES];
    int size = 0;
    for (int index = 0; dcs->piece && sent == ESP_OK && (size = dcs->piece(index, piece)) > 0; index++) {
        sent = send_steps(dcs, piece, (size_t) size);
    }
    sent = size < 0 ? ESP_FAIL : sent;
#endif
    if (sent != ESP_OK) {
        return sent;
    }
    return dcs->bgr ? send_madctl(dcs) : ESP_OK;   /* the table's own byte already stands when nothing moved it */
}

static esp_err_t dcs_delete(esp_lcd_panel_t *panel)
{
    free(__containerof(panel, dcs_t, base));
    return ESP_OK;
}

static esp_err_t dcs_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end, const void *color_data)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    int first_column = x_start + dcs->gap_x, last_column = x_end - 1 + dcs->gap_x;
    int first_row = y_start + dcs->gap_y, last_row = y_end - 1 + dcs->gap_y;
    uint8_t columns[4] = {first_column >> 8, first_column & 0xFF, last_column >> 8, last_column & 0xFF};
    uint8_t rows[4] = {first_row >> 8, first_row & 0xFF, last_row >> 8, last_row & 0xFF};
    size_t window = dcs->dialect->byte_window ? 2 : 4;
    if (dcs->dialect->byte_window) {   /* two bounds of one byte each */
        columns[0] = (uint8_t) first_column, columns[1] = (uint8_t) last_column;
        rows[0] = (uint8_t) first_row, rows[1] = (uint8_t) last_row;
    }
    esp_err_t sent = send(dcs, dcs->dialect->column, columns, window);
    sent = sent ? sent : send(dcs, dcs->dialect->row, rows, window);
    return sent ? sent : send_pixels(dcs, color_data, (size_t) (x_end - x_start) * (size_t) (y_end - y_start) * 2);
}

static esp_err_t dcs_invert(esp_lcd_panel_t *panel, bool inverted)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    return send(dcs, inverted ? dcs->dialect->invert_on : dcs->dialect->invert_off, NULL, 0);
}

static esp_err_t dcs_mirror(esp_lcd_panel_t *panel, bool x_axis, bool y_axis)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    dcs->mirror_x = x_axis;
    dcs->mirror_y = y_axis;
    return send_madctl(dcs);
}

static esp_err_t dcs_swap_axes(esp_lcd_panel_t *panel, bool swap)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    dcs->swap_xy = swap;
    return send_madctl(dcs);
}

static esp_err_t dcs_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    dcs->gap_x = x_gap;
    dcs->gap_y = y_gap;
    return ESP_OK;
}

static esp_err_t dcs_display(esp_lcd_panel_t *panel, bool on)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    return send(dcs, on ? dcs->dialect->display_on : dcs->dialect->display_off, NULL, 0);
}

esp_err_t dcs_panel_new(esp_lcd_panel_io_handle_t io, const dcs_panel_config_t *config, esp_lcd_panel_handle_t *out)
{
    bool steps = config && config->init && config->init_size;
#if CONFIG_BOARD_IO_INIT_TABLE
    steps = steps || (config && config->piece && !config->init_size);
#endif
    if (!io || !steps || !out || (unsigned) config->dialect >= sizeof DIALECTS / sizeof DIALECTS[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    dcs_t *dcs = calloc(1, sizeof *dcs);
    if (!dcs) {
        return ESP_ERR_NO_MEM;
    }
    if (config->reset_gpio >= 0) {
        gpio_config_t output = {.pin_bit_mask = 1ULL << config->reset_gpio, .mode = GPIO_MODE_OUTPUT};
        if (gpio_config(&output) != ESP_OK) {
            free(dcs);
            return ESP_FAIL;
        }
    }
    dcs->io = io;
    dcs->dialect = &DIALECTS[config->dialect];
    dcs->reset_gpio = config->reset_gpio;
    dcs->bgr = config->bgr;
#if CONFIG_BOARD_IO_INIT_TABLE
    dcs->quad = config->quad;
    dcs->reset_high = config->reset_high;
    dcs->piece = config->piece;
#endif
    dcs->init = config->init;
    dcs->init_size = config->init_size;
    dcs->base = (esp_lcd_panel_t) {.reset = dcs_reset, .init = dcs_init, .del = dcs_delete, .draw_bitmap = dcs_draw_bitmap, .invert_color = dcs_invert,
                                   .mirror = dcs_mirror, .swap_xy = dcs_swap_axes, .set_gap = dcs_set_gap, .disp_on_off = dcs_display};
    *out = &dcs->base;
    return ESP_OK;
}
