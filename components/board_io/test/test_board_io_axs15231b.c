/* @req HW-68. The AXS15231B's start through board_io on a fake component, its on/off flag taken both ways: as "off" (esp_lcd_axs15231b
 * 1.0.0 to 2.1.1~1) and as "on" (esp_lcd's own sense). The last command on the io must be 29h. Nothing here ran on a display. */
#include <stdio.h>

#include "board_io_display.h"
#include "idf_all.h"

static bool s_flag_means_off;
static int s_last, s_io_object;
static esp_lcd_panel_t s_panel;

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *parameters, size_t size)
{
    (void) parameters;
    s_last = io == (esp_lcd_panel_io_handle_t) &s_io_object && !size ? command : -1;
    return ESP_OK;
}

static esp_err_t component_display(esp_lcd_panel_t *panel, bool flag)
{
    (void) panel;
    s_last = 0x02 << 24 | (flag == s_flag_means_off ? 0x28 : 0x29) << 8;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_axs15231b(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config, esp_lcd_panel_handle_t *out)
{
    (void) io;
    (void) config;
    s_panel = (esp_lcd_panel_t) {.disp_on_off = component_display};
    *out = &s_panel;
    return ESP_OK;
}

/* The component's default table ends 13h, 11h, 29h, 2Ch, 22h (all pixels black). */
esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel) { (void) panel; s_last = 0x02 << 24 | 0x22 << 8; return ESP_OK; }
esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel) { (void) panel; return ESP_OK; }
esp_err_t esp_lcd_panel_swap_xy(esp_lcd_panel_handle_t panel, bool swap) { (void) panel; (void) swap; return ESP_OK; }
esp_err_t esp_lcd_panel_mirror(esp_lcd_panel_handle_t panel, bool x, bool y) { (void) panel; (void) x; (void) y; return ESP_OK; }
esp_err_t esp_lcd_panel_set_gap(esp_lcd_panel_handle_t panel, int x, int y) { (void) panel; (void) x; (void) y; return ESP_OK; }
esp_err_t esp_lcd_panel_invert_color(esp_lcd_panel_handle_t panel, bool on) { (void) panel; (void) on; return ESP_OK; }
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on) { return panel->disp_on_off(panel, on); }

int main(void)
{
    int failed = 0;
    for (int off_sense = 0; off_sense < 2; off_sense++) {
        s_flag_means_off = off_sense;
        board_io_panel_args_t args = {.io = (esp_lcd_panel_io_handle_t) &s_io_object, .reset_gpio = -1, .quad = true};
        esp_lcd_panel_handle_t panel = NULL;
        failed |= board_io_panel_driver(BOARD_IO_PANEL_AXS15231B)->create(&args, &panel) != ESP_OK;
        board_io_screen_start(panel, &(board_io_screen_start_t) {.set_mirror = true});
        int started = s_last;
        esp_lcd_panel_disp_on_off(panel, false);
        failed |= started != 0x02002900 || s_last != 0x02002800;
        printf("component flag means %s: start ends %08X, off sends %08X\n", off_sense ? "off" : "on", (unsigned) started, (unsigned) s_last);
    }
    board_io_panel_args_t spi = {.io = (esp_lcd_panel_io_handle_t) &s_io_object, .reset_gpio = -1};
    failed |= board_io_panel_driver(BOARD_IO_PANEL_AXS15231B)->create(&spi, &(esp_lcd_panel_handle_t) {NULL}) != ESP_ERR_NOT_SUPPORTED;
    return failed;
}
