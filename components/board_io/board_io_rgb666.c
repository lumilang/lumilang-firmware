/* @req HW-283. See board_io_rgb666.h. The init, orientation and invert stay the linked ILI9488 driver's, so a board behaves as on i80. */
#include "sdkconfig.h"
#if CONFIG_BOARD_IO_DRIVER_ILI9488_SPI

#include <stdlib.h>

#include "board_io_rgb666.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { COLUMN_ADDRESS = 0x2A, ROW_ADDRESS = 0x2B, MEMORY_WRITE = 0x2C };

typedef struct {
    esp_lcd_panel_t           base;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t    inner;
    uint8_t                  *staging;
    int                       gap_x, gap_y;
} rgb666_t;

void board_io_rgb666_convert(const uint16_t *from, uint8_t *to, size_t pixels)
{
    for (size_t index = 0; index < pixels; index++, to += 3) {
        unsigned pixel = from[index];
        to[0] = (uint8_t) (((pixel >> 8) & 0xF8) | ((pixel >> 13) & 0x04));
        to[1] = (uint8_t) ((pixel >> 3) & 0xFC);
        to[2] = (uint8_t) (((pixel << 3) & 0xF8) | ((pixel >> 2) & 0x04));
    }
}

static esp_err_t send_window(const rgb666_t *panel, int command, int first, int last)
{
    const uint8_t bounds[4] = {(uint8_t) (first >> 8), (uint8_t) first, (uint8_t) (last >> 8), (uint8_t) last};
    return esp_lcd_panel_io_tx_param(panel->io, command, bounds, sizeof bounds);
}

/* Every slice but the last is sent before the next is written over it (tx_param returns once it is out); the last is
 * queued as colour data, so one draw_bitmap answers with one on_color_trans_done. The next draw's first tx_param
 * waits for that queued slice before anything writes the buffer again. */
static esp_err_t rgb666_draw_bitmap(esp_lcd_panel_t *base, int x_start, int y_start, int x_end, int y_end, const void *color_data)
{
    rgb666_t *panel = __containerof(base, rgb666_t, base);
    int width = x_end - x_start;
    if (width <= 0 || width > BOARD_IO_RGB666_SLICE_PIXELS || y_end <= y_start) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint16_t *from = color_data;
    esp_err_t sent = send_window(panel, COLUMN_ADDRESS, x_start + panel->gap_x, x_end - 1 + panel->gap_x);
    for (int row = y_start; row < y_end && sent == ESP_OK;) {
        int rows = BOARD_IO_RGB666_SLICE_PIXELS / width;
        rows = rows < y_end - row ? rows : y_end - row;
        sent = send_window(panel, ROW_ADDRESS, row + panel->gap_y, row + rows - 1 + panel->gap_y);
        if (sent != ESP_OK) {
            break;
        }
        size_t pixels = (size_t) width * (size_t) rows;
        board_io_rgb666_convert(from, panel->staging, pixels);
        from += pixels;
        row += rows;
        sent = row < y_end ? esp_lcd_panel_io_tx_param(panel->io, MEMORY_WRITE, panel->staging, pixels * 3)
                           : esp_lcd_panel_io_tx_color(panel->io, MEMORY_WRITE, panel->staging, pixels * 3);
    }
    return sent;
}

#define INNER(panel) (__containerof(panel, rgb666_t, base)->inner)

/* ILI9488 datasheet V100 p.150 and p.309: Sleep Out no sooner than 120 ms after a reset; the linked driver waits 10 or 20. */
static esp_err_t rgb666_reset(esp_lcd_panel_t *panel)
{
    esp_err_t reset = INNER(panel)->reset(INNER(panel));
    vTaskDelay(pdMS_TO_TICKS(BOARD_IO_RGB666_RESET_WAIT_MS));
    return reset;
}
static esp_err_t rgb666_init(esp_lcd_panel_t *panel) { return INNER(panel)->init(INNER(panel)); }
static esp_err_t rgb666_invert(esp_lcd_panel_t *panel, bool on) { return INNER(panel)->invert_color(INNER(panel), on); }
static esp_err_t rgb666_mirror(esp_lcd_panel_t *panel, bool x, bool y) { return INNER(panel)->mirror(INNER(panel), x, y); }
static esp_err_t rgb666_swap_xy(esp_lcd_panel_t *panel, bool swap) { return INNER(panel)->swap_xy(INNER(panel), swap); }
static esp_err_t rgb666_display(esp_lcd_panel_t *panel, bool on) { return INNER(panel)->disp_on_off(INNER(panel), on); }

static esp_err_t rgb666_set_gap(esp_lcd_panel_t *base, int x_gap, int y_gap)
{
    rgb666_t *panel = __containerof(base, rgb666_t, base);
    panel->gap_x = x_gap;
    panel->gap_y = y_gap;
    return ESP_OK;
}

static esp_err_t rgb666_delete(esp_lcd_panel_t *base)
{
    rgb666_t *panel = __containerof(base, rgb666_t, base);
    esp_err_t deleted = panel->inner->del(panel->inner);
    heap_caps_free(panel->staging);
    free(panel);
    return deleted;
}

esp_err_t board_io_rgb666_new(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t inner, esp_lcd_panel_handle_t *out)
{
    rgb666_t *panel = calloc(1, sizeof *panel);
    uint8_t *staging = heap_caps_malloc(BOARD_IO_RGB666_SLICE_PIXELS * 3, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!panel || !staging) {
        heap_caps_free(staging);
        free(panel);
        inner->del(inner);
        return ESP_ERR_NO_MEM;
    }
    panel->io = io;
    panel->inner = inner;
    panel->staging = staging;
    panel->base = (esp_lcd_panel_t) {.reset = rgb666_reset, .init = rgb666_init, .del = rgb666_delete, .draw_bitmap = rgb666_draw_bitmap,
                                     .invert_color = rgb666_invert, .mirror = rgb666_mirror, .swap_xy = rgb666_swap_xy,
                                     .set_gap = rgb666_set_gap, .disp_on_off = rgb666_display};
    *out = &panel->base;
    return ESP_OK;
}
#endif
