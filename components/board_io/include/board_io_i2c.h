#pragma once
/* The one place an I2C bus is opened: a pin pair gets its bus on first use, every later asker gets the same handle
 * until it is closed, and each part attaches to it. Only the i2c_master driver; the legacy one on the same port aborts at boot. @req HW-48 */
#include "driver/i2c_master.h"

/* 0 waits forever: a wedged bus would stall its task for good. */
#define BOARD_IO_I2C_TIMEOUT_MS 50

/* The bus on this SDA/SCL pair, opened by the first call; NULL when the chip has no free port. */
i2c_master_bus_handle_t board_io_i2c_bus(int sda, int scl);

/* The bus given back, its port free for another pair; no device may still be attached (ESP_ERR_NOT_FOUND: not one of ours). @req HW-152 */
esp_err_t board_io_i2c_bus_close(i2c_master_bus_handle_t bus);

/* Returns error; a timeout resets the bus so the next transaction starts from idle. */
esp_err_t board_io_i2c_note(i2c_master_bus_handle_t bus, esp_err_t error);
