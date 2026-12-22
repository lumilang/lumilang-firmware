/* @req HW-248. The esp_lcd io and i80 bus as epd_parallel.c uses them, ahead of epd_stub/ on the include path. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"
typedef struct epd_parallel_fake_bus *esp_lcd_i80_bus_handle_t;
typedef struct { int unused; } esp_lcd_panel_io_event_data_t;
typedef bool (*esp_lcd_panel_io_color_trans_done_cb_t)(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context);
#include "esp_lcd_io_i80_config.h"   /* probe/test/host/idf, last on the include path */
esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *parameters, size_t size);
esp_err_t esp_lcd_panel_io_tx_color(esp_lcd_panel_io_handle_t io, int command, const void *color, size_t size);
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io);
esp_err_t esp_lcd_del_i80_bus(esp_lcd_i80_bus_handle_t bus);
