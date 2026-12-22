/* The i80 io's settings and constructor as ESP-IDF declares them, shared by idf_all.h and board_io's epd_parallel_stub; the
 * includer has declared the io and bus handles and esp_lcd_panel_io_color_trans_done_cb_t. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct {
    int cs_gpio_num;
    uint32_t pclk_hz;
    size_t trans_queue_depth;
    esp_lcd_panel_io_color_trans_done_cb_t on_color_trans_done;
    void *user_ctx;
    int lcd_cmd_bits, lcd_param_bits;
    struct { unsigned dc_idle_level, dc_cmd_level, dc_dummy_level, dc_data_level; } dc_levels;
    struct { unsigned cs_active_high : 1, reverse_color_bits : 1,
             swap_color_bytes : 1, pclk_active_neg : 1, pclk_idle_low : 1; } flags;
} esp_lcd_panel_io_i80_config_t;
esp_err_t esp_lcd_new_panel_io_i80(esp_lcd_i80_bus_handle_t bus,
                                   const esp_lcd_panel_io_i80_config_t *c,
                                   esp_lcd_panel_io_handle_t *out);
