#pragma once
/* The buses and ports the board file exposes to plugins (HW-58, board_ports.h), for cap_i2c and cap_uart. Nothing
 * is opened until a plugin asks; an I2C bus is the panel's own handle (board_io_i2c.c). @req HW-58 */
#include <stdbool.h>
#include <stdint.h>

/* Boot: the board whose rows apply. */
void panel_ports_start(const char *board);

/* Exposed I2C buses and UART ports on this board; what ctrl_caps() announces. */
int panel_ports_count(char kind);

/* The exposed I2C bus `index`, opened on first ask; NULL when the board exposes none or the chip has no port left. */
void *panel_ports_i2c_bus(uint8_t index);

/* A board part holds `address` on exposed bus `index` (true, too, for a bus that is not exposed). */
bool panel_ports_i2c_reserved(uint8_t index, uint8_t address);

/* The exposed UART `index`'s pins; false when there is none. */
bool panel_ports_uart_pins(uint8_t index, int *tx, int *rx);
