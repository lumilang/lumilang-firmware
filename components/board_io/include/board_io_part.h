/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51 @req DEV-44 @req DEV-67 @req HW-237 @req HW-260. The setup line's `part=`: I2C parts by chip, bus, address and interrupt
 * pin, then the chip's values. IDF-free, so plain cc tests it. */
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
#define BOARD_IO_PART_TEXT 105     /* "ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,aht20:touch:0x38:48:48:1,icm42670:touch:0x68:48": the longest a composed line or a board file needs */

typedef enum {
    BOARD_IO_PART_INA226, BOARD_IO_PART_RX8130, BOARD_IO_PART_PCF85063, BOARD_IO_PART_PCF8563, BOARD_IO_PART_VEML7700,
    BOARD_IO_PART_BMI270, BOARD_IO_PART_AHT20, BOARD_IO_PART_AHT30, BOARD_IO_PART_BQ27220, BOARD_IO_PART_BQ27427, BOARD_IO_PART_MAX17048, BOARD_IO_PART_AXP192, BOARD_IO_PART_AXP202,
    BOARD_IO_PART_AXP2101, BOARD_IO_PART_SY6970, BOARD_IO_PART_QMI8658, BOARD_IO_PART_ICM42670, BOARD_IO_PART_LSM6DS, BOARD_IO_PART_TPS65185, BOARD_IO_PART_TPS65186,
    BOARD_IO_PART_IQS323, BOARD_IO_PART_KXTJ3, BOARD_IO_PART_BMA530, BOARD_IO_PART_SHT4X, BOARD_IO_PART_SHTC3, BOARD_IO_PART_SHT3X,
    BOARD_IO_PART_AXP2101_CORES3, BOARD_IO_PART_AXP2101_AMOLED206,
    BOARD_IO_PART_CHIPS
} board_io_part_chip_t;

/* What a chip is for: a line has one of each. */
typedef enum { BOARD_IO_PURPOSE_POWER_MONITOR, BOARD_IO_PURPOSE_CLOCK, BOARD_IO_PURPOSE_LIGHT, BOARD_IO_PURPOSE_MOTION, BOARD_IO_PURPOSE_CLIMATE, BOARD_IO_PURPOSE_PANEL_POWER,
               BOARD_IO_PURPOSE_KEYS, BOARD_IO_PURPOSE_PANEL_RAIL } board_io_part_purpose_t;

/* The INA226's values, in the order the line gives them. */
enum { BOARD_IO_INA226_SHUNT_RESISTANCE, BOARD_IO_INA226_ORIENTATION, BOARD_IO_INA226_CELLS };
/* A climate sensor's one value after its rail GPIO: the level that powers it. */
enum { BOARD_IO_SENSOR_RAIL_LEVEL };
/* The GPIOs a part holds, -1 for none: a bus of its own (none on the line's tsda/tscl pair), the switch of its supply, its interrupt
 * line. The panel drives those before the interrupt. */
enum { BOARD_IO_PART_SDA, BOARD_IO_PART_SCL, BOARD_IO_PART_RAIL, BOARD_IO_PART_INTERRUPT, BOARD_IO_PART_PINS };
/* An e-paper PMIC's values: VCOM in millivolts below ground (-1: the chip's stored one), then the IO expander pins of WAKEUP, PWRUP and
 * VCOM_CTRL (HW-237). */
enum { BOARD_IO_EPD_POWER_VCOM_MILLIVOLTS, BOARD_IO_EPD_POWER_PIN_WAKEUP, BOARD_IO_EPD_POWER_PIN_PWRUP, BOARD_IO_EPD_POWER_PIN_VCOM_CTRL };
/* The IQS323 touch bar's values are its channel (0-2, each once) for the key set's first, second and third key. */

typedef struct {
    board_io_part_chip_t chip;
    uint8_t              purpose;                        /* board_io_part_purpose_t */
    uint8_t              address;
    int8_t               pins[BOARD_IO_PART_PINS];
    int32_t              values[BOARD_IO_PART_VALUES];   /* ina226: shunt 1-9999999 micro-ohms, orientation 1, -1 or 0 (unknown), cells 1-8;
                                                            aht20, aht30, sht4x, shtc3, sht3x: the rail's level 0 or 1; tps65185, tps65186: VCOM 0-5110 mV or -1,
                                                            three different expander pins 0-15; iqs323: three channels; others: none */
} board_io_part_t;

/* The items of a `part=` value, whose form and chips HW-172, HW-237 and HW-260 give: one chip of each purpose, each bus address once, and
 * only chips this image drives. How many, 0 for "", or -1 for anything else (entries then undefined). */
int board_io_part_parse(const char *text, board_io_part_t entries[BOARD_IO_PART_MAX]);

#define BOARD_IO_PART_BIT(chip) (1u << (chip))

/* The `part=` text to open one of `chips` (BOARD_IO_PART_BIT()s) from: the line's, else the board file's for a line that names
 * other parts but none of them; NULL when neither declares one, and then no bus is touched. */
const char *board_io_part_source(const char *line_parts, const char *board_file_parts, unsigned chips);

/* The entry of `chip` among `count`, or NULL. */
const board_io_part_t *board_io_part_find(const board_io_part_t *entries, int count, board_io_part_chip_t chip);
