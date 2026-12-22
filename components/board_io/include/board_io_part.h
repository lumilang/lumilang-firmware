/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51 @req DEV-44 @req HW-237 @req HW-260. The setup line's `part=`: I2C parts by chip, bus, address and interrupt pin, then the chip's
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
    BOARD_IO_PART_BMI270, BOARD_IO_PART_LSM6DS, BOARD_IO_PART_TPS65185, BOARD_IO_PART_TPS65186, BOARD_IO_PART_IQS323
} board_io_part_chip_t;
typedef enum { BOARD_IO_PART_BUS_TOUCH } board_io_part_bus_t;   /* the line's tsda/tscl pair */

/* The INA226's values, in the order the line gives them. */
enum { BOARD_IO_INA226_SHUNT_RESISTANCE, BOARD_IO_INA226_ORIENTATION, BOARD_IO_INA226_CELLS };
/* An e-paper PMIC's values: VCOM in millivolts below ground (-1: the chip's stored one), then the IO expander pins of WAKEUP, PWRUP and
 * VCOM_CTRL (HW-237). */
enum { BOARD_IO_EPD_POWER_VCOM_MILLIVOLTS, BOARD_IO_EPD_POWER_PIN_WAKEUP, BOARD_IO_EPD_POWER_PIN_PWRUP, BOARD_IO_EPD_POWER_PIN_VCOM_CTRL };
/* The IQS323 touch bar's values are its channel (0-2, each once) for the key set's first, second and third key. */

typedef struct {
    board_io_part_chip_t chip;
    board_io_part_bus_t  bus;
    uint8_t              address;
    int                  interrupt;                      /* a GPIO, -1 for `-` */
    int32_t              values[BOARD_IO_PART_VALUES];   /* ina226: shunt 1-9999999 micro-ohms, orientation 1, -1 or 0 (unknown), cells 1-8;
                                                            tps65185, tps65186: VCOM 0-5110 mV or -1, three different expander pins 0-15;
                                                            iqs323: three channels; others: none */
} board_io_part_t;

/* `chip:bus:address:interrupt` items then the chip's values, comma apart: ina226 (three values), rx8130, pcf85063, pcf8563,
 * veml7700, bmi270, lsm6ds (none), tps65185, tps65186 (four), iqs323 (three, RDY as interrupt); bus touch; address 0x08-0x77
 * as 0x and two hex digits; interrupt a GPIO 0-48 without a leading zero, or `-`; one chip per purpose and per address. An
 * image built without the lsm6ds, PMIC or iqs323 driver refuses a line naming one. How many items, 0 for "", or -1 for anything
 * else (entries then undefined). */
int board_io_part_parse(const char *text, board_io_part_t entries[BOARD_IO_PART_MAX]);

#define BOARD_IO_PART_BIT(chip) (1u << (chip))

/* The `part=` text to open one of `chips` (BOARD_IO_PART_BIT()s) from: the line's, else the board file's for a line that names
 * other parts but none of them; NULL when neither declares one, and then no bus is touched. */
const char *board_io_part_source(const char *line_parts, const char *board_file_parts, unsigned chips);

/* The entry of `chip` among `count`, or NULL. */
const board_io_part_t *board_io_part_find(const board_io_part_t *entries, int count, board_io_part_chip_t chip);
