#pragma once
/* The one place an I2C bus is opened, and who owns it (@req HW-48 @req HW-159): board_io owns the bus of a pin pair
 * and counts its leases. The first lease opens it, every later one gets the same handle, each part attaches its own
 * device, and the last release closes it. A task releases only what it leased; the table is locked, so tasks on two
 * cores may lease at once. Only the i2c_master driver; the legacy one on the same port aborts at boot. */
#include "board_io.h"
#include "driver/i2c_master.h"

/* 0 waits forever: a wedged bus would stall its task for good. */
#define BOARD_IO_I2C_TIMEOUT_MS 50

/* No glitch filter, what every part but the probe's touch test has always had. */
#define BOARD_IO_I2C_UNFILTERED 0

/* The bus on this SDA/SCL pair, opened by the first lease; NULL when the chip has no free port. The opener's glitch
 * filter (SCL/SDA pulses of that many clocks or fewer are ignored) is the bus's; a later lease cannot change it. */
i2c_master_bus_handle_t board_io_i2c_lease(int sda, int scl, uint8_t ignored_pulse_clocks);

/* One lease given back. The last one closes the bus and frees its port, unless a device is still attached: then the
 * bus stays open, unleased, and the error says so (ESP_ERR_NOT_FOUND: not one of ours; INVALID_STATE: no lease held). @req HW-152 */
esp_err_t board_io_i2c_release(i2c_master_bus_handle_t bus);

/* @req HW-90 @req HW-154. What a board's revision probe asks of `bus`: an address that answers, and a 16-bit register's byte. */
board_io_revision_bus_t board_io_i2c_revision_asker(i2c_master_bus_handle_t bus);

/* Returns error; a timeout resets the bus so the next transaction starts from idle. */
esp_err_t board_io_i2c_note(i2c_master_bus_handle_t bus, esp_err_t error);
