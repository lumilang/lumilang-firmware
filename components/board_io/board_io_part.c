/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51 @req DEV-44. Strict on purpose, as board_io_out.c: a part read with a wrong shunt reports a wrong current,
 * so the value is refused whole, never half read. */
#include "board_io_part.h"
#include "board_io_tokens.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#define ITEM_TEXT 34   /* "ina226:touch:0x41:48:9999999:-1:8", the longest item, and a terminator */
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

typedef enum { PURPOSE_POWER_MONITOR, PURPOSE_CLOCK, PURPOSE_LIGHT_SENSOR, PURPOSE_MOTION_SENSOR } purpose_t;

/* Each chip's name on the line, how many values follow its interrupt, and what it is for: a line has one of each purpose. */
static const struct {
    const char *name;
    int         values;
    purpose_t   purpose;
} CHIPS[] = {
    [BOARD_IO_PART_INA226] = {"ina226", 3, PURPOSE_POWER_MONITOR},
    [BOARD_IO_PART_RX8130] = {"rx8130", 0, PURPOSE_CLOCK},
    [BOARD_IO_PART_PCF85063] = {"pcf85063", 0, PURPOSE_CLOCK},
    [BOARD_IO_PART_PCF8563] = {"pcf8563", 0, PURPOSE_CLOCK},
    [BOARD_IO_PART_VEML7700] = {"veml7700", 0, PURPOSE_LIGHT_SENSOR},
    [BOARD_IO_PART_BMI270] = {"bmi270", 0, PURPOSE_MOTION_SENSOR},
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_MOTION_LSM6DS)   /* last, so an image without the driver keeps its table's size */
    [BOARD_IO_PART_LSM6DS] = {"lsm6ds", 0, PURPOSE_MOTION_SENSOR},
#endif
};

/* The chip `name` names, or -1. */
static int chip_of(const char *name)
{
    for (int chip = 0; chip < (int) (sizeof CHIPS / sizeof CHIPS[0]); chip++) {
        if (!strcmp(name, CHIPS[chip].name)) {
            return chip;
        }
    }
    return -1;
}

/* One item, already cut from the value, into `entry`; false when it is not whole. */
static bool item_parse(char *item, board_io_part_t *entry)
{
    char *token[TOKENS_MAX];
    int tokens = board_io_tokens_split(item, token, TOKENS_MAX);
    int32_t interrupt = -1;
    memset(entry, 0, sizeof *entry);
    int chip = tokens > 0 ? chip_of(token[0]) : -1;
    if (chip < 0 || tokens != 4 + CHIPS[chip].values || strcmp(token[1], "touch")) {
        return false;
    }
    entry->chip = (board_io_part_chip_t) chip;
    entry->bus = BOARD_IO_PART_BUS_TOUCH;
    int address = address_of(token[2]);
    if (address < 0 || (strcmp(token[3], "-") && !number_of(token[3], 0, 48, &interrupt))) {
        return false;
    }
    entry->address = (uint8_t) address;
    entry->interrupt = interrupt;
    if (entry->chip != BOARD_IO_PART_INA226) {
        return true;
    }
    int32_t *values = entry->values;
    return number_of(token[4], 1, 9999999, &values[BOARD_IO_INA226_SHUNT_RESISTANCE])
        && number_of(token[5], -1, 1, &values[BOARD_IO_INA226_ORIENTATION])
        && number_of(token[6], 1, 8, &values[BOARD_IO_INA226_CELLS]);
}

/* True when no entry before `count` serves the same purpose or sits at the same bus address. */
static bool entry_new(const board_io_part_t *entries, int count)
{
    for (int earlier = 0; earlier < count; earlier++) {
        if (CHIPS[entries[earlier].chip].purpose == CHIPS[entries[count].chip].purpose
            || (entries[earlier].bus == entries[count].bus && entries[earlier].address == entries[count].address)) {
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
