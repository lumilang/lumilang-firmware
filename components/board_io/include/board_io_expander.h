/* @req HW-67. An I2C IO expander behind a board's panel reset, power, backlight or touch reset. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_io.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct board_io_expander_s *board_io_expander_handle_t;

/* The expander on `bus` at `address`; ESP_ERR_NOT_SUPPORTED for a chip with no driver here, ESP_ERR_NOT_FOUND for
 * a PI4IOE5V6408 address whose id register says otherwise. */
esp_err_t board_io_expander_open(i2c_master_bus_handle_t bus, board_io_expander_kind_t kind, uint8_t address,
                                 board_io_expander_handle_t *out);
/* The handle's I2C devices and memory given back; the chip keeps the levels it was told. NULL is fine. */
void board_io_expander_close(board_io_expander_handle_t expander);
/* An I2C address the expander decodes besides its own, which no other part on its bus may be sent to; 0 none.
 * The CH422G takes 0x38 as its IO-output register, the FT5x06's address. */
uint16_t board_io_expander_claims(board_io_expander_kind_t kind);
/* `pin` driven as an output at `level`. CH422G pins 0-7 are its IO0-IO7; AW9523 pins 0-7 are P0_0-P0_7 and 8-15 P1_0-P1_7. */
esp_err_t board_io_expander_set(board_io_expander_handle_t expander, int pin, bool level);
/* `pin` an input on the chip's pull-up, never driven high: a line in a lower-voltage domain (the Tab5's LCD
 * reset). ESP_ERR_NOT_SUPPORTED on a chip with no pull-up control here (all but the PI4IOE5V6408). */
esp_err_t board_io_expander_release(board_io_expander_handle_t expander, int pin);
