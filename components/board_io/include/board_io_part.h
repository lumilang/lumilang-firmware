/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51 @req DEV-44 @req HW-237. The setup line's `part=`: I2C parts by chip, bus, address and interrupt pin, then the chip's
 * values. IDF-free, so plain cc tests it. */
#pragma once

#include <stdint.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
/* An image without the e-paper PMIC driver takes no PMIC part and keeps the three values it had before, so its size stays (HW-237). */
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_EPD_POWER)
#define BOARD_IO_PART_EPD_POWER 1
#define BOARD_IO_PART_VALUES 4
#else
#define BOARD_IO_PART_EPD_POWER 0
#define BOARD_IO_PART_VALUES 3
#endif

#define BOARD_IO_PART_MAX 4
#define BOARD_IO_PART_TEXT 101     /* "ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,veml7700:touch:0x10:48,bmi270:touch:0x68:48": one of each purpose but panel power */

typedef enum {
    BOARD_IO_PART_INA226, BOARD_IO_PART_RX8130, BOARD_IO_PART_PCF85063, BOARD_IO_PART_PCF8563, BOARD_IO_PART_VEML7700,
    BOARD_IO_PART_BMI270, BOARD_IO_PART_LSM6DS, BOARD_IO_PART_TPS65185, BOARD_IO_PART_TPS65186
} board_io_part_chip_t;
typedef enum { BOARD_IO_PART_BUS_TOUCH } board_io_part_bus_t;   /* the line's tsda/tscl pair */

/* The INA226's values, in the order the line gives them. */
enum { BOARD_IO_INA226_SHUNT_RESISTANCE, BOARD_IO_INA226_ORIENTATION, BOARD_IO_INA226_CELLS };
/* An e-paper PMIC's values: VCOM in millivolts below ground (-1: the chip's stored one), then the IO expander pins of WAKEUP, PWRUP and
 * VCOM_CTRL (HW-237). */
enum { BOARD_IO_EPD_POWER_VCOM_MILLIVOLTS, BOARD_IO_EPD_POWER_PIN_WAKEUP, BOARD_IO_EPD_POWER_PIN_PWRUP, BOARD_IO_EPD_POWER_PIN_VCOM_CTRL };

typedef struct {
    board_io_part_chip_t chip;
    board_io_part_bus_t  bus;
    uint8_t              address;
    int                  interrupt;                      /* a GPIO, -1 for `-` */
    int32_t              values[BOARD_IO_PART_VALUES];   /* ina226: shunt 1-9999999 micro-ohms, orientation 1, -1 or 0 (unknown), cells 1-8;
                                                            tps65185, tps65186: VCOM 0-5110 mV or -1, three different expander pins 0-15; others: none */
} board_io_part_t;

/* `chip:bus:address:interrupt` items then the chip's values, comma apart: the power monitor ina226 (three values), a clock
 * rx8130, pcf85063 or pcf8563, the light sensor veml7700 or a motion sensor bmi270 or lsm6ds (none; lsm6ds only in an image
 * built with its driver, every other image refuses the line), the e-paper PMIC tps65185 or tps65186 (four values; only where the
 * image carries CONFIG_BOARD_IO_EPD_POWER, and always on the host), bus touch, address 0x08-0x77 as 0x
 * and two hex digits, interrupt a GPIO 0-48 without a leading zero or `-`; one chip of each purpose and each bus address once.
 * How many items, 0 for "", or -1 for anything else (entries then undefined). */
int board_io_part_parse(const char *text, board_io_part_t entries[BOARD_IO_PART_MAX]);

/* The entry of `chip` among `count`, or NULL. */
const board_io_part_t *board_io_part_find(const board_io_part_t *entries, int count, board_io_part_chip_t chip);
