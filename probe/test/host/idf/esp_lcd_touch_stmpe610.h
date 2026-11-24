#pragma once
#include "idf_all.h"
/* board_io_touch_spi.c names these; the sim answers them through SIM_TOUCH_PART=STMPE610@CS. */
#define ESP_LCD_TOUCH_IO_SPI_STMPE610_CONFIG(cs) { .cs_gpio_num = (cs), .dc_gpio_num = -1, .spi_mode = 0, \
    .pclk_hz = 1000000, .trans_queue_depth = 1, .lcd_cmd_bits = 8, .lcd_param_bits = 8 }
esp_err_t esp_lcd_touch_new_spi_stmpe610(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                   esp_lcd_touch_handle_t *out);
