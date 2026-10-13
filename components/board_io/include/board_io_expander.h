/* @req HW-67. An I2C IO expander behind a board's panel reset, power, backlight or touch reset. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_io.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct board_io_expander_s *board_io_expander_handle_t;

/* The expander on `bus` at `address`; ESP_ERR_NOT_SUPPORTED for a chip with no driver here. */
esp_err_t board_io_expander_open(i2c_master_bus_handle_t bus, board_io_expander_kind_t kind, uint8_t address,
                                 board_io_expander_handle_t *out);
/* An I2C address the expander decodes besides its own, which no other part on its bus may be sent to; 0 none.
 * The CH422G takes 0x38 as its IO-output register, the FT5x06's address. */
uint16_t board_io_expander_claims(board_io_expander_kind_t kind);
/* `pin` driven as an output at `level`. CH422G pins 0-7 are its IO0-IO7. */
esp_err_t board_io_expander_set(board_io_expander_handle_t expander, int pin, bool level);
