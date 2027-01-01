/* @req HW-97. The esp_lcd call trace both host fakes write: one text line per call, so the probe's and the panel's streams diff. */
#pragma once

#include "dcs_panel.h"
#include "idf_all.h"

void lcd_trace_reset(void);
void lcd_trace_line(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* draw_bitmap runs collapse to the first window and a count: the strips are not the contract. */
void lcd_trace_draw(int x0, int y0, int x1, int y1);
const char *lcd_trace_text(void);

void lcd_trace_spi_bus(const spi_bus_config_t *config);
void lcd_trace_io_spi(const esp_lcd_panel_io_spi_config_t *config);
void lcd_trace_i80_bus(const esp_lcd_i80_bus_config_t *config);
void lcd_trace_io_i80(const esp_lcd_panel_io_i80_config_t *config);
void lcd_trace_rgb(const esp_lcd_rgb_panel_config_t *config);
/* A controller opened through dcs_panel.c. */
void lcd_trace_dcs(const dcs_panel_config_t *config);
/* The stand-in init rows for `driver`, as the command bytes the io would carry. */
void lcd_trace_panel_init(const char *driver, bool bgr);
