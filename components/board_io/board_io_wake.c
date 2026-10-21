/* @req HW-173 @req PWR-9 */
#include "board_io_wake.h"

#include <stdbool.h>
#include <string.h>

static int letter_index(const char *letters, char letter)
{
    const char *found = letter ? strchr(letters, letter) : NULL;
    return found ? (int) (found - letters) : -1;
}

/* A decimal number without a leading zero up to `top`, or -1. */
static int number_of(const char *text, size_t length, int top)
{
    if (!length || length > 2 || (length == 2 && text[0] == '0')) return -1;
    int value = 0;
    for (size_t at = 0; at < length; at++) {
        if (text[at] < '0' || text[at] > '9') return -1;
        value = value * 10 + (text[at] - '0');
    }
    return value <= top ? value : -1;
}

/* modes in the order a o l d h p, none twice, at least one: their bits, or 0. */
static int modes_of(const char *text, size_t length)
{
    int mask = 0, last = -1;
    for (size_t at = 0; at < length; at++) {
        int mode = letter_index("aoldhp", text[at]);
        if (mode <= last) return 0;
        mask |= 1 << mode;
        last = mode;
    }
    return mask;
}

/* Splits "a.b.c" into seven parts, false when there are not exactly that many. */
static bool split_fields(const char *token, size_t length, const char *part[7], size_t size[7])
{
    size_t found = 0, start = 0;
    for (size_t at = 0; at <= length; at++) {
        if (at < length && token[at] != '.') continue;
        if (found == 7) return false;
        part[found] = token + start;
        size[found++] = at - start;
        start = at + 1;
    }
    return found == 7;
}

static bool one_letter(const char *part, size_t size, const char *letters, uint8_t *index)
{
    int at = size == 1 ? letter_index(letters, part[0]) : -1;
    *index = (uint8_t) at;
    return at >= 0;
}

static bool id_ok(const char *id, size_t size)
{
    for (size_t at = 0; at < size; at++)
        if (!((id[at] >= 'a' && id[at] <= 'z') || (id[at] >= '0' && id[at] <= '9') || id[at] == '_')) return false;
    return size >= 1 && size <= 8;
}

static bool token_of(const char *token, size_t length, board_io_wake_t *row)
{
    const char *part[7];
    size_t size[7];
    if (!split_fields(token, length, part, size) || !id_ok(part[0], size[0])) return false;
    bool no_pin = size[2] == 1 && part[2][0] == '-';
    row->pin = no_pin ? -1 : number_of(part[2], size[2], BOARD_IO_WAKE_PIN_MAX);
    row->mode_mask = (uint16_t) modes_of(part[5], size[5]);
    if (!one_letter(part[1], size[1], "gtsnxmripvuc", &row->class_index) || (row->pin < 0 && !no_pin) ||
        !one_letter(part[3], size[3], "lhe", &row->level_index) || !one_letter(part[4], size[4], "nudx", &row->pull_index) || !row->mode_mask ||
        !one_letter(part[6], size[6], "cdshpki", &row->action_index)) return false;
    memcpy(row->name, part[0], size[0]);
    row->name[size[0]] = '\0';
    return true;
}

int board_io_wake_parse(const char *text, board_io_wake_t rows[BOARD_IO_WAKE_MAX])
{
    size_t length = strlen(text);
    if (!length) return 0;
    if (length > BOARD_IO_WAKE_TEXT) return -1;
    int count = 0;
    for (const char *token = text; token; ) {
        const char *comma = strchr(token, ',');
        size_t size = comma ? (size_t) (comma - token) : strlen(token);
        if (count == BOARD_IO_WAKE_MAX || !token_of(token, size, &rows[count])) return -1;
        for (int before = 0; before < count; before++)
            if (!strcmp(rows[before].name, rows[count].name) || (rows[count].pin >= 0 && rows[before].pin == rows[count].pin)) return -1;
        count++;
        token = comma ? comma + 1 : NULL;
    }
    return count;
}
