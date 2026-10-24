#pragma once
/* @req HW-67. What board_io_expander.c names of espressif/esp_io_expander; test_board_io_expander_holds.c opens no TCA9554 or XL9535. */
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
typedef struct esp_io_expander_s *esp_io_expander_handle_t;
typedef enum { IO_EXPANDER_INPUT, IO_EXPANDER_OUTPUT } esp_io_expander_dir_t;
esp_err_t esp_io_expander_new_i2c_tca9554(i2c_master_bus_handle_t bus, uint32_t address, esp_io_expander_handle_t *out);
esp_err_t esp_io_expander_new_i2c_tca95xx_16bit(i2c_master_bus_handle_t bus, uint32_t address, esp_io_expander_handle_t *out);
esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t chip, uint32_t mask, esp_io_expander_dir_t direction);
esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t chip, uint32_t mask, uint8_t level);
esp_err_t esp_io_expander_del(esp_io_expander_handle_t chip);
