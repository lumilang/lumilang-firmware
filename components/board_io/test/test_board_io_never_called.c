/* @req HW-157. What board_io_panel.c (screen start included) and board_io_st7701.c name and test_board_io_line.c never calls, so they link. No
 * includes on purpose: the IDF stubs' prototypes would not match. */
#include <stdlib.h>

#define NEVER_CALLED(name) int name(void) { abort(); }   // namecheck: ok each is an ESP-IDF or FreeRTOS name
NEVER_CALLED(esp_lcd_new_panel_ili9341) NEVER_CALLED(esp_lcd_new_panel_ili9488) NEVER_CALLED(esp_lcd_new_panel_st7789)
NEVER_CALLED(esp_lcd_new_panel_st7796) NEVER_CALLED(esp_lcd_new_panel_gc9a01) NEVER_CALLED(esp_lcd_new_panel_st7735)
NEVER_CALLED(esp_lcd_new_panel_axs15231b) NEVER_CALLED(esp_lcd_new_panel_sh8601) NEVER_CALLED(esp_lcd_new_panel_co5300)
NEVER_CALLED(epd_panel_new) NEVER_CALLED(dcs_panel_new) NEVER_CALLED(vTaskDelay) NEVER_CALLED(gpio_set_level) NEVER_CALLED(gpio_config)
NEVER_CALLED(esp_rom_delay_us) NEVER_CALLED(epd_colour_profile) NEVER_CALLED(board_io_spi_io_open) NEVER_CALLED(esp_lcd_panel_io_del)
NEVER_CALLED(esp_lcd_panel_reset) NEVER_CALLED(esp_lcd_panel_init) NEVER_CALLED(esp_lcd_panel_set_gap) NEVER_CALLED(esp_lcd_panel_disp_on_off)
NEVER_CALLED(esp_lcd_panel_io_tx_param) NEVER_CALLED(esp_lcd_panel_swap_xy) NEVER_CALLED(esp_lcd_panel_invert_color) NEVER_CALLED(esp_lcd_panel_mirror)

