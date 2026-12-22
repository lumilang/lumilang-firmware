/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51 @req DEV-44. The setup line's `part=`: I2C parts by chip, bus, address and interrupt pin, then the chip's
 * values. IDF-free, so plain cc tests it. */
#pragma once

#include <stdint.h>

#define BOARD_IO_PART_MAX 4
#define BOARD_IO_PART_TEXT 101     /* "ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,veml7700:touch:0x10:48,bmi270:touch:0x68:48": one of each purpose */
#define BOARD_IO_PART_VALUES 3

typedef enum {
    BOARD_IO_PART_INA226, BOARD_IO_PART_RX8130, BOARD_IO_PART_PCF85063, BOARD_IO_PART_PCF8563, BOARD_IO_PART_VEML7700,
    BOARD_IO_PART_BMI270, BOARD_IO_PART_LSM6DS
} board_io_part_chip_t;
typedef enum { BOARD_IO_PART_BUS_TOUCH } board_io_part_bus_t;   /* the line's tsda/tscl pair */

/* The INA226's values, in the order the line gives them. */
enum { BOARD_IO_INA226_SHUNT_RESISTANCE, BOARD_IO_INA226_ORIENTATION, BOARD_IO_INA226_CELLS };

typedef struct {
    board_io_part_chip_t chip;
    board_io_part_bus_t  bus;
    uint8_t              address;
    int                  interrupt;                      /* a GPIO, -1 for `-` */
    int32_t              values[BOARD_IO_PART_VALUES];   /* ina226: shunt 1-9999999 micro-ohms, orientation 1, -1 or 0 (unknown), cells 1-8; others: none */
} board_io_part_t;

/* `chip:bus:address:interrupt` items then the chip's values, comma apart: the power monitor ina226 (three values), a clock
 * rx8130, pcf85063 or pcf8563, the light sensor veml7700 or a motion sensor bmi270 or lsm6ds (none; lsm6ds only in an image
 * built with its driver, every other image refuses the line), bus touch, address 0x08-0x77 as 0x
 * and two hex digits, interrupt a GPIO 0-48 without a leading zero or `-`; one chip of each purpose and each bus address once.
 * How many items, 0 for "", or -1 for anything else (entries then undefined). */
int board_io_part_parse(const char *text, board_io_part_t entries[BOARD_IO_PART_MAX]);

/* The entry of `chip` among `count`, or NULL. */
const board_io_part_t *board_io_part_find(const board_io_part_t *entries, int count, board_io_part_chip_t chip);
