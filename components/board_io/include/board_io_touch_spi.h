/* @req HW-40 @req HW-66 @req HW-87. The SPI touch controllers, opened and read the same way by the panel and the probe:
 * the XPT2046 and the STMPE610 on SPI2_HOST, the display's bus, or on a bus of their own where the board wires one. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_io.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_lcd_touch.h"

typedef struct { int clock, data_out, data_in; } board_io_touch_spi_bus_t;

typedef struct {
    const board_io_touch_spi_bus_t *own_bus;   /* NULL: the display's */
    int      chip_select;
    int      x_max, y_max;                  /* the controller's frame, before the swap */
    bool     swap_xy, mirror_x, mirror_y;
    void   (*process_coordinates)(esp_lcd_touch_handle_t touch, uint16_t *x, uint16_t *y, uint16_t *strength,
                                  uint8_t *count, uint8_t max);   /* NULL: none; an XPT2046's raw counts arrive here */
} board_io_touch_spi_t;

/* An XPT2046 (600 kHz, polled) or an STMPE610 through esp_lcd_touch, on the bus the display already opened or on `own_bus`,
 * which takes SPI3_HOST. ESP_ERR_NOT_SUPPORTED where this image leaves CONFIG_BOARD_IO_TOUCH_SPI off or the chip has no
 * third SPI host (C3); on failure nothing is left open.
 * `io` (may be NULL) gets the device to delete after the touch handle. */
esp_err_t board_io_touch_open_spi(board_io_touch_kind_t kind, const board_io_touch_spi_t *config, esp_lcd_touch_handle_t *touch,
                                  esp_lcd_panel_io_handle_t *io);

/* One XPT2046 on a chip select, read by command: through an SPI device on the display's bus, or, with `clock` >= 0,
 * by hand on the three pins named (the lines stay the caller's to set up). */
#define BOARD_IO_XPT2046_PROBE_HZ 1000000   /* the datasheet's DCLK ceiling is 2.5 MHz; the panel runs 600 kHz */

typedef struct {
    spi_device_handle_t device;
    int                 chip_select, clock, data_out, data_in;
} board_io_xpt2046_t;

typedef struct { int z1, z2, x, y; } board_io_xpt2046_sample_t;   /* 12-bit counts, -1 where the bus refused */

/* The device on the display's bus (a no-op for a hand-driven wire); false when the bus refused the chip select. */
bool board_io_xpt2046_attach(board_io_xpt2046_t *wire);
void board_io_xpt2046_detach(board_io_xpt2046_t *wire);
/* Z1, Z2, a discarded X (it settles late after Z, as the esp_lcd driver also drops it), then X and Y. */
void board_io_xpt2046_sample(const board_io_xpt2046_t *wire, board_io_xpt2046_sample_t *sample);
