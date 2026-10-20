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
/* quad is the vendor config's use_qspi_interface, buffer whether a staging buffer size was given; -1 when the driver takes none. */
void lcd_trace_panel_new(const char *driver, const esp_lcd_panel_dev_config_t *config, int quad, int buffer);
/* The stand-in init rows for `driver`, as the command bytes the io would carry. */
void lcd_trace_panel_init(const char *driver, bool bgr);
/* The generic device config both fakes give a dcs_panel_new row, so a driver called with it is traced like the vendor ones. */
esp_lcd_panel_dev_config_t lcd_trace_dcs_device(const dcs_panel_config_t *config);
