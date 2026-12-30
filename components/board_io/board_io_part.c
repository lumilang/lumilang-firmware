/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51 @req DEV-44 @req DEV-67 @req PWR-11 @req PWR-12 @req PWR-13 @req PWR-15 @req HW-237 @req HW-260. Strict on purpose, as board_io_out.c: a part read with a wrong shunt reports a wrong current,
 * so the value is refused whole, never half read. */
#include "board_io_part.h"
#include "board_io_tokens.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#else
#define CONFIG_PANEL_SENSOR_ON_BOARD 1
#define CONFIG_PANEL_SENSOR_AHT30 1
#define CONFIG_PANEL_SENSOR_AHT20 1   /* the host tests read every chip */
#define CONFIG_PANEL_SENSOR_SHT4X 1
#define CONFIG_PANEL_SENSOR_SHTC3 1
#define CONFIG_PANEL_SENSOR_SHT3X 1
#define CONFIG_BOARD_IO_MOTION_QMI8658 1
#define CONFIG_BOARD_IO_MOTION_ICM42670 1
#define CONFIG_BOARD_IO_MOTION_KXTJ3 1
#define CONFIG_BOARD_IO_MOTION_BMA530 1
#define CONFIG_PANEL_POWER_TI_GAUGE 1
#define CONFIG_PANEL_POWER_MAX17048 1
#define CONFIG_PANEL_POWER_PMIC 1
#define CONFIG_PANEL_POWER_SY6970 1
#endif

#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_TOUCH_BAR)
#define TOUCH_BAR_READ 1   /* an image without the driver keeps its parser as it was */
#else
#define TOUCH_BAR_READ 0
#endif
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_MOTION_LSM6DS)
#define LSM6DS_READ 1
#else
#define LSM6DS_READ 0
#endif

#if BOARD_IO_PART_EPD_POWER
#define ITEM_TEXT 37   /* "tps65185:touch:0x68:48:5110:15:14:13", the longest item, and a terminator */
#else
#define ITEM_TEXT 34   /* "ina226:touch:0x41:48:9999999:-1:8" */
#endif
#define TOKENS_MAX (4 + BOARD_IO_PART_VALUES)
#define DIGITS_MAX 7

static bool is_digit(char symbol) { return symbol >= '0' && symbol <= '9'; }

/* A decimal in low..high: an optional minus, 1-7 digits, no leading zero and no "-0". */
static bool number_of(const char *token, long low, long high, int32_t *value)
{
    bool negative = token[0] == '-';
    const char *digits = token + negative;
    size_t length = strlen(digits);
    if (length < 1 || length > DIGITS_MAX || (digits[0] == '0' && (length > 1 || negative))) {
        return false;
    }
    long number = 0;
    for (size_t at = 0; at < length; at++) {
        if (!is_digit(digits[at])) {
            return false;
        }
        number = number * 10 + digits[at] - '0';
    }
    number = negative ? -number : number;
    *value = (int32_t) number;
    return number >= low && number <= high;
}

/* 0x08-0x77 written as 0x or 0X and two hex digits; -1 otherwise. */
static int address_of(const char *token)
{
    if (strlen(token) != 4 || token[0] != '0' || (token[1] != 'x' && token[1] != 'X')) {
        return -1;
    }
    int high = board_io_hex_digit(token[2]), low = board_io_hex_digit(token[3]);
    int address = high < 0 || low < 0 ? -1 : high * 16 + low;
    return address >= 0x08 && address <= 0x77 ? address : -1;
}

/* Each chip's name on the line, how many values follow its interrupt, and what it is for: a line has one of each purpose. An
 * image without a chip's driver has no row for it, so it refuses the name (DEV-67); the chips composed setup lines carry are in
 * every image. */
typedef struct {
    char    name[9];
    uint8_t chip, values, purpose;
} part_row_t;

static const part_row_t CHIPS[] = {
    {"ina226", BOARD_IO_PART_INA226, 3, BOARD_IO_PURPOSE_POWER_MONITOR},
    {"rx8130", BOARD_IO_PART_RX8130, 0, BOARD_IO_PURPOSE_CLOCK},
    {"pcf85063", BOARD_IO_PART_PCF85063, 0, BOARD_IO_PURPOSE_CLOCK},
    {"pcf8563", BOARD_IO_PART_PCF8563, 0, BOARD_IO_PURPOSE_CLOCK},
    {"veml7700", BOARD_IO_PART_VEML7700, 0, BOARD_IO_PURPOSE_LIGHT},
    {"bmi270", BOARD_IO_PART_BMI270, 0, BOARD_IO_PURPOSE_MOTION},
#if CONFIG_PANEL_SENSOR_AHT20
    {"aht20", BOARD_IO_PART_AHT20, 2, BOARD_IO_PURPOSE_CLIMATE},
#endif
#if CONFIG_PANEL_SENSOR_AHT30
    {"aht30", BOARD_IO_PART_AHT30, 2, BOARD_IO_PURPOSE_CLIMATE},
#endif
#if CONFIG_PANEL_SENSOR_SHT4X
    {"sht4x", BOARD_IO_PART_SHT4X, 2, BOARD_IO_PURPOSE_CLIMATE},
#endif
#if CONFIG_PANEL_SENSOR_SHTC3
    {"shtc3", BOARD_IO_PART_SHTC3, 2, BOARD_IO_PURPOSE_CLIMATE},
#endif
#if CONFIG_PANEL_SENSOR_SHT3X
    {"sht3x", BOARD_IO_PART_SHT3X, 2, BOARD_IO_PURPOSE_CLIMATE},
#endif
#if CONFIG_BOARD_IO_MOTION_QMI8658
    {"qmi8658", BOARD_IO_PART_QMI8658, 0, BOARD_IO_PURPOSE_MOTION},
#endif
#if CONFIG_BOARD_IO_MOTION_ICM42670
    {"icm42670", BOARD_IO_PART_ICM42670, 0, BOARD_IO_PURPOSE_MOTION},
#endif
#if CONFIG_BOARD_IO_MOTION_KXTJ3
    {"kxtj3", BOARD_IO_PART_KXTJ3, 0, BOARD_IO_PURPOSE_MOTION},
#endif
#if CONFIG_BOARD_IO_MOTION_BMA530
    {"bma530", BOARD_IO_PART_BMA530, 0, BOARD_IO_PURPOSE_MOTION},
#endif
#if CONFIG_PANEL_POWER_TI_GAUGE
    {"bq27220", BOARD_IO_PART_BQ27220, 0, BOARD_IO_PURPOSE_POWER_MONITOR},
    {"bq27427", BOARD_IO_PART_BQ27427, 0, BOARD_IO_PURPOSE_POWER_MONITOR},
#endif
#if CONFIG_PANEL_POWER_MAX17048
    {"max17048", BOARD_IO_PART_MAX17048, 0, BOARD_IO_PURPOSE_POWER_MONITOR},
#endif
#if CONFIG_PANEL_POWER_PMIC
    {"axp192", BOARD_IO_PART_AXP192, 0, BOARD_IO_PURPOSE_POWER_MONITOR},
    {"axp202", BOARD_IO_PART_AXP202, 0, BOARD_IO_PURPOSE_POWER_MONITOR},
    {"axp2101", BOARD_IO_PART_AXP2101, 0, BOARD_IO_PURPOSE_POWER_MONITOR},
#endif
#if CONFIG_PANEL_POWER_SY6970
    {"sy6970", BOARD_IO_PART_SY6970, 0, BOARD_IO_PURPOSE_POWER_MONITOR},
#endif
#if LSM6DS_READ
    {"lsm6ds", BOARD_IO_PART_LSM6DS, 0, BOARD_IO_PURPOSE_MOTION},
#endif
#if BOARD_IO_PART_EPD_POWER
    {"tps65185", BOARD_IO_PART_TPS65185, 4, BOARD_IO_PURPOSE_PANEL_POWER},
    {"tps65186", BOARD_IO_PART_TPS65186, 4, BOARD_IO_PURPOSE_PANEL_POWER},
#endif
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_PMIC_PANEL)   /* @req HW-285 */
    {"cores3bl", BOARD_IO_PART_AXP2101_CORES3, 0, BOARD_IO_PURPOSE_PANEL_RAIL},
    {"ws206pwr", BOARD_IO_PART_AXP2101_AMOLED206, 0, BOARD_IO_PURPOSE_PANEL_RAIL},
#endif
#if TOUCH_BAR_READ
    {"iqs323", BOARD_IO_PART_IQS323, 3, BOARD_IO_PURPOSE_KEYS},
#endif
};

/* The row `name` names, or NULL. */
static const part_row_t *row_of(const char *name)
{
    for (size_t row = 0; row < sizeof CHIPS / sizeof CHIPS[0]; row++) {
        if (!strcmp(name, CHIPS[row].name)) {
            return &CHIPS[row];
        }
    }
    return NULL;
}

/* `touch`, or `sda.scl`: two different GPIOs 0-48 of a bus the board declares beside it. */
static bool bus_parse(char *text, int8_t pins[BOARD_IO_PART_PINS])
{
    memset(pins, -1, BOARD_IO_PART_PINS);
    if (!strcmp(text, "touch")) {
        return true;
    }
    char *dot = strchr(text, '.');
    int32_t sda, scl;
    if (!dot) {
        return false;
    }
    *dot = '\0';
    if (!number_of(text, 0, 48, &sda) || !number_of(dot + 1, 0, 48, &scl) || sda == scl) {
        return false;
    }
    pins[BOARD_IO_PART_SDA] = (int8_t) sda;
    pins[BOARD_IO_PART_SCL] = (int8_t) scl;
    return true;
}

#if BOARD_IO_PART_EPD_POWER
/* An e-paper PMIC's VCOM, 0-5110 mV in 10 mV steps or -1 for the chip's stored one, and three different expander pins 0-15, from `token[4]` on. */
static bool panel_power_values(char *const *token, int32_t *values)
{
    for (int pin = BOARD_IO_EPD_POWER_PIN_WAKEUP; pin <= BOARD_IO_EPD_POWER_PIN_VCOM_CTRL; pin++) {
        if (!number_of(token[4 + pin], 0, 15, &values[pin])) {
            return false;
        }
        for (int earlier = BOARD_IO_EPD_POWER_PIN_WAKEUP; earlier < pin; earlier++) {
            if (values[earlier] == values[pin]) {
                return false;
            }
        }
    }
    int32_t *vcom = &values[BOARD_IO_EPD_POWER_VCOM_MILLIVOLTS];
    return number_of(token[4 + BOARD_IO_EPD_POWER_VCOM_MILLIVOLTS], -1, 5110, vcom) && (*vcom == -1 || *vcom % 10 == 0);
}
#endif

#if TOUCH_BAR_READ
/* A touch bar's RDY pin, which it needs (no RDY, no window to read in), and its three channels 0-2, each once, from `token[4]` on. */
static bool touch_bar_values(char *const *token, board_io_part_t *entry)
{
    int32_t *values = entry->values;
    return entry->pins[BOARD_IO_PART_INTERRUPT] >= 0 && number_of(token[4], 0, 2, &values[0]) && number_of(token[5], 0, 2, &values[1])
        && number_of(token[6], 0, 2, &values[2]) && values[0] != values[1] && values[1] != values[2] && values[0] != values[2];
}
#endif

/* The chip's own values, `token[4]` on, into `entry`; false when one is out of its range. */
static bool values_parse(char *const *token, board_io_part_t *entry)
{
    int32_t *values = entry->values;
#if CONFIG_PANEL_SENSOR_ON_BOARD
    if (entry->purpose == BOARD_IO_PURPOSE_CLIMATE) {
        int32_t rail;
        bool read = number_of(token[4], -1, 48, &rail) && number_of(token[5], 0, 1, &values[BOARD_IO_SENSOR_RAIL_LEVEL]);
        entry->pins[BOARD_IO_PART_RAIL] = read ? (int8_t) rail : -1;
        return read;
    }
#endif
#if BOARD_IO_PART_EPD_POWER
    if (entry->purpose == BOARD_IO_PURPOSE_PANEL_POWER) {
        return panel_power_values(token, values);
    }
#endif
#if TOUCH_BAR_READ
    if (entry->purpose == BOARD_IO_PURPOSE_KEYS) {
        return touch_bar_values(token, entry);
    }
#endif
    if (entry->chip != BOARD_IO_PART_INA226) {
        return true;
    }
    return number_of(token[4], 1, 9999999, &values[BOARD_IO_INA226_SHUNT_RESISTANCE])
        && number_of(token[5], -1, 1, &values[BOARD_IO_INA226_ORIENTATION])
        && number_of(token[6], 1, 8, &values[BOARD_IO_INA226_CELLS]);
}

/* One item, already cut from the value, into `entry`; false when it is not whole. */
static bool item_parse(char *item, board_io_part_t *entry)
{
    char *token[TOKENS_MAX];
    int tokens = board_io_tokens_split(item, token, TOKENS_MAX);
    int32_t interrupt = -1;
    memset(entry, 0, sizeof *entry);
    const part_row_t *row = tokens > 0 ? row_of(token[0]) : NULL;
    if (!row || tokens != 4 + row->values || !bus_parse(token[1], entry->pins)) {
        return false;
    }
    entry->chip = (board_io_part_chip_t) row->chip;
    entry->purpose = row->purpose;
    int address = address_of(token[2]);
    if (address < 0 || (strcmp(token[3], "-") && !number_of(token[3], 0, 48, &interrupt))) {
        return false;
    }
    entry->address = (uint8_t) address;
    entry->pins[BOARD_IO_PART_INTERRUPT] = (int8_t) interrupt;
    return values_parse(token, entry);
}

/* True when no entry before `count` serves the same purpose or sits at the same bus address. */
static bool entry_new(const board_io_part_t *entries, int count)
{
    const board_io_part_t *added = &entries[count];
    for (const board_io_part_t *earlier = entries; earlier < added; earlier++) {
        if (earlier->purpose == added->purpose
            || (earlier->address == added->address && !memcmp(earlier->pins, added->pins, BOARD_IO_PART_RAIL))) {   /* -1s on the touch pair */
            return false;
        }
    }
    return true;
}

int board_io_part_parse(const char *text, board_io_part_t entries[BOARD_IO_PART_MAX])
{
    if (!text || strlen(text) >= BOARD_IO_PART_TEXT) {
        return -1;
    }
    int count = 0;
    for (const char *at = text; *at; count++, at += *at == ',') {
        char item[ITEM_TEXT];
        if (count == BOARD_IO_PART_MAX || !(at = board_io_item_cut(at, item, sizeof item)) || !item_parse(item, &entries[count])
            || !entry_new(entries, count)) {
            return -1;
        }
    }
    return count;
}

const board_io_part_t *board_io_part_find(const board_io_part_t *entries, int count, board_io_part_chip_t chip)
{
    for (int entry = 0; entry < count; entry++) {
        if (entries[entry].chip == chip) {
            return &entries[entry];
        }
    }
    return NULL;
}

static bool names_chip(const char *parts, unsigned chips)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse(parts, entries);
    for (int index = 0; index < count; index++) {
        if (chips & BOARD_IO_PART_BIT(entries[index].chip)) {
            return true;
        }
    }
    return false;
}

const char *board_io_part_source(const char *line_parts, const char *board_file_parts, unsigned chips)
{
    if (names_chip(line_parts, chips)) {
        return line_parts;
    }
    return line_parts[0] && names_chip(board_file_parts, chips) ? board_file_parts : NULL;
}
