/* @req HW-165. An esp_lcd panel for a controller on the MIPI DCS command set (window 2A/2B/2C, invert 20/21, display 28/29, MADCTL 36), 16 bits a pixel,
 * whose init is a table. The table goes out byte for byte; orientation and colour order start from the MADCTL it ends on, so the first picture is
 * the vendor's own rotation 0, and mirror, swap and bgr only move bits from there. */
#include "dcs_panel.h"

#include <stdint.h>
#include <stdlib.h>

#include "driver/gpio.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum {
    DCS_CASET = 0x2A, DCS_PASET = 0x2B, DCS_RAMWR = 0x2C, DCS_INVOFF = 0x20, DCS_INVON = 0x21,
    DCS_DISPOFF = 0x28, DCS_DISPON = 0x29, DCS_MADCTL = 0x36,
    MADCTL_BGR = 0x08, MADCTL_MV = 0x20, MADCTL_MX = 0x40, MADCTL_MY = 0x80,
    RESET_LOW_MS = 20, RESET_SETTLE_MS = 120,
};

typedef struct {
    esp_lcd_panel_t               base;
    esp_lcd_panel_io_handle_t     io;
    int                           reset_gpio;
    bool                          bgr, mirror_x, mirror_y, swap_xy;
    uint8_t                       madctl_base;   /* what the table's last MADCTL wrote, else 0 */
    int                           gap_x, gap_y;
    const board_io_lcd_command_t *init;
    int                           init_count;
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
    value ^= panel->bgr ? MADCTL_BGR : 0;
    value ^= panel->mirror_x ? MADCTL_MX : 0;
    value ^= panel->mirror_y ? MADCTL_MY : 0;
    value ^= panel->swap_xy ? MADCTL_MV : 0;
    return value;
}

static esp_err_t send_madctl(const dcs_t *panel)
{
    uint8_t value = madctl_value(panel);
    return esp_lcd_panel_io_tx_param(panel->io, DCS_MADCTL, &value, 1);
}

static esp_err_t dcs_reset(esp_lcd_panel_t *panel)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    if (dcs->reset_gpio >= 0) {
        gpio_set_level(dcs->reset_gpio, 0);
        pause_ms(RESET_LOW_MS);
        gpio_set_level(dcs->reset_gpio, 1);
        pause_ms(RESET_SETTLE_MS);
    }
    return ESP_OK;
}

static esp_err_t dcs_init(esp_lcd_panel_t *panel)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    for (int step = 0; step < dcs->init_count; step++) {
        const board_io_lcd_command_t *each = &dcs->init[step];
        esp_err_t sent = esp_lcd_panel_io_tx_param(dcs->io, each->command, each->data, each->length);
        if (sent != ESP_OK) {
            return sent;
        }
        if (each->command == DCS_MADCTL && each->length == 1) {
            dcs->madctl_base = ((const uint8_t *) each->data)[0];
        }
        pause_ms(each->delay_ms);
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
    esp_err_t sent = esp_lcd_panel_io_tx_param(dcs->io, DCS_CASET, columns, sizeof columns);
    sent = sent ? sent : esp_lcd_panel_io_tx_param(dcs->io, DCS_PASET, rows, sizeof rows);
    return sent ? sent : esp_lcd_panel_io_tx_color(dcs->io, DCS_RAMWR, color_data, (size_t) (x_end - x_start) * (size_t) (y_end - y_start) * 2);
}

static esp_err_t dcs_invert(esp_lcd_panel_t *panel, bool inverted)
{
    dcs_t *dcs = __containerof(panel, dcs_t, base);
    return esp_lcd_panel_io_tx_param(dcs->io, inverted ? DCS_INVON : DCS_INVOFF, NULL, 0);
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
    return esp_lcd_panel_io_tx_param(dcs->io, on ? DCS_DISPON : DCS_DISPOFF, NULL, 0);
}

esp_err_t dcs_panel_new(esp_lcd_panel_io_handle_t io, const dcs_panel_config_t *config, esp_lcd_panel_handle_t *out)
{
    if (!io || !config || !config->init || config->init_count <= 0 || !out) {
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
    dcs->reset_gpio = config->reset_gpio;
    dcs->bgr = config->bgr;
    dcs->init = config->init;
    dcs->init_count = config->init_count;
    dcs->base = (esp_lcd_panel_t) {.reset = dcs_reset, .init = dcs_init, .del = dcs_delete, .draw_bitmap = dcs_draw_bitmap, .invert_color = dcs_invert,
                                   .mirror = dcs_mirror, .swap_xy = dcs_swap_axes, .set_gap = dcs_set_gap, .disp_on_off = dcs_display};
    *out = &dcs->base;
    return ESP_OK;
}
