/* @req HW-83 @req HW-67 @req HW-183. Strict on purpose: a value the panel drives at boot is refused whole, never half read. */
#include "board_io_power.h"

#include <stdbool.h>
#include <string.h>
#include <strings.h>

/* A GPIO number at *at, 0-48 with no leading zero; -1 when there is none. */
static int gpio_at(const char **at)
{
    const char *text = *at;
    if (text[0] < '0' || text[0] > '9' || (text[0] == '0' && text[1] >= '0' && text[1] <= '9')) {
        return -1;
    }
    int gpio = text[0] - '0';
    if (text[1] >= '0' && text[1] <= '9') {
        gpio = gpio * 10 + text[1] - '0';
        text++;
    }
    *at = text + 1;
    return gpio <= 48 ? gpio : -1;
}

/* `:L` at *at and the comma after it, unless it ends the text; false on anything else. */
static bool level_at(const char **at, int *level)
{
    const char *text = *at;
    if (text[0] != ':' || (text[1] != '0' && text[1] != '1')) {
        return false;
    }
    *level = text[1] - '0';
    *at = text + 2 + (text[2] == ',');
    return !text[2] || (text[2] == ',' && text[3]);
}

/* One `G:L` at *at and the comma after it, unless it ends the text; false on anything else. */
static bool pair_at(const char **at, int *gpio, int *level)
{
    *gpio = gpio_at(at);
    return *gpio >= 0 && level_at(at, level);
}

int board_io_power_parse(const char *text, int *pins, int *levels)
{
    if (!text || strlen(text) >= BOARD_IO_POWER_TEXT) {
        return -1;
    }
    int count = 0;
    for (const char *at = text; *at; count++) {
        if (count == BOARD_IO_POWER_MAX || !pair_at(&at, &pins[count], &levels[count])) {
            return -1;
        }
        for (int earlier = 0; earlier < count; earlier++) {
            if (pins[earlier] == pins[count]) {
                return -1;
            }
        }
    }
    return count;
}

/* One bsense= item of `length` bytes at `text` into *fact; false when it is no form the item takes. */
static bool sense_item(const char *text, size_t length, board_io_sense_t *fact)
{
    char pair[sizeof "48:1"];
    int pins[BOARD_IO_POWER_MAX], levels[BOARD_IO_POWER_MAX];
    *fact = (board_io_sense_t) {BOARD_IO_SENSE_NONE, -1, -1};
    if (length == 1 && text[0] == '-') {
        return true;
    }
    if (length == strlen("current_sign") && !strncmp(text, "current_sign", length)) {
        fact->form = BOARD_IO_SENSE_CURRENT_SIGN;
        return true;
    }
    if (length >= sizeof pair) {
        return false;
    }
    memcpy(pair, text, length);
    pair[length] = '\0';
    if (board_io_power_parse(pair, pins, levels) != 1) {
        return false;
    }
    *fact = (board_io_sense_t) {BOARD_IO_SENSE_PIN, pins[0], levels[0]};
    return true;
}

int board_io_sense_parse(const char *text, board_io_sense_t facts[BOARD_IO_SENSE_FACTS])
{
    if (!text || strlen(text) >= BOARD_IO_SENSE_TEXT) {
        return -1;
    }
    int count = 0;
    bool read = false;
    for (const char *at = text; *at; count++) {
        size_t length = strcspn(at, ",");
        if (count == BOARD_IO_SENSE_FACTS || !sense_item(at, length, &facts[count]) || (at[length] == ',' && !at[length + 1])) {
            return -1;
        }
        read |= facts[count].form != BOARD_IO_SENSE_NONE;
        at += length + (at[length] == ',');
    }
    for (int fact = count; fact < BOARD_IO_SENSE_FACTS; fact++) {
        facts[fact] = (board_io_sense_t) {BOARD_IO_SENSE_NONE, -1, -1};
    }
    return count && !read ? -1 : count;
}

static int hex_digit(char digit)
{
    return digit >= '0' && digit <= '9' ? digit - '0' : digit >= 'a' && digit <= 'f' ? digit - 'a' + 10
           : digit >= 'A' && digit <= 'F' ? digit - 'A' + 10 : -1;
}

/* One `0xAA:P:L` at *at and the comma after it, unless it ends the text; false on anything else. */
static bool hold_at(const char **at, board_io_expander_hold_t *hold)
{
    const char *text = *at;
    if (strncasecmp(text, "0x", 2)) {
        return false;
    }
    int high = hex_digit(text[2]), low = high < 0 ? -1 : hex_digit(text[3]);
    if (low < 0 || text[4] != ':') {
        return false;
    }
    hold->address = high * 16 + low;
    *at = text + 5;
    hold->pin = gpio_at(at);
    return hold->address >= 0x08 && hold->address <= 0x77 && hold->pin >= 0 && hold->pin <= 15
           && level_at(at, &hold->level);
}

int board_io_expander_holds_parse(const char *text, board_io_expander_hold_t *holds)
{
    if (!text || strlen(text) >= BOARD_IO_HOLD_TEXT) {
        return -1;
    }
    int count = 0;
    for (const char *at = text; *at; count++) {
        if (count == BOARD_IO_HOLD_MAX || !hold_at(&at, &holds[count])) {
            return -1;
        }
        for (int earlier = 0; earlier < count; earlier++) {
            if (holds[earlier].address == holds[count].address && holds[earlier].pin == holds[count].pin) {
                return -1;
            }
        }
    }
    return count;
}

static bool charge_pin_allowed(const char *board, const board_io_charge_pin_t *allowed, const board_io_expander_hold_t *hold)
{
    for (const board_io_charge_pin_t *row = allowed; board && row && row->board; row++) {
        if (!strcmp(row->board, board) && row->address == hold->address && row->pin == hold->pin) {
            return true;
        }
    }
    return false;
}

int board_io_charge_holds_parse(const char *text, const char *board, const board_io_charge_pin_t *allowed,
                                board_io_expander_hold_t *holds)
{
    int count = board_io_expander_holds_parse(text, holds);
    for (int hold = 0; hold < count; hold++) {
        if (!charge_pin_allowed(board, allowed, &holds[hold])) {
            return -1;
        }
    }
    return count;
}

int board_io_holds_merge(const board_io_expander_hold_t *plain, int plain_count, const board_io_expander_hold_t *charge,
                         int charge_count, board_io_expander_hold_t *merged)
{
    int count = 0;
    for (int hold = 0; hold < plain_count; hold++) {
        merged[count++] = plain[hold];
    }
    for (int hold = 0; hold < charge_count; hold++) {
        int slot = 0;
        while (slot < count && (merged[slot].address != charge[hold].address || merged[slot].pin != charge[hold].pin)) {
            slot++;
        }
        merged[slot] = charge[hold];
        count += slot == count;
    }
    return count;
}
