/* @req HW-172 @req DEV-42. Strict on purpose: a value that drives a load at boot is refused whole, never half read; only
 * the boot word forgives. */
#include "board_io_out.h"
#include "board_io_tokens.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ITEM_TEXT 24       /* the longest item and its terminator */
#define TOKENS_MAX 6       /* kind, three pins, level, boot */
#define BOOT_WORD_MAX 8

static bool is_digit(char symbol) { return symbol >= '0' && symbol <= '9'; }
static bool is_word_symbol(char symbol)
{
    return is_digit(symbol) || (symbol >= 'a' && symbol <= 'z') || (symbol >= 'A' && symbol <= 'Z') || symbol == '_';
}

/* A GPIO: one or two digits, no leading zero, 0-48; -1 otherwise. */
static int pin_of(const char *token)
{
    size_t length = strlen(token);
    if (length < 1 || length > 2 || !is_digit(token[0]) || (length == 2 && (token[0] == '0' || !is_digit(token[1])))) {
        return -1;
    }
    int pin = length == 2 ? (token[0] - '0') * 10 + token[1] - '0' : token[0] - '0';
    return pin <= 48 ? pin : -1;
}

/* The boot word of an item: the three known words, any other well-formed word read as off and marked unknown; false for
 * a token that is no word at all. */
static bool boot_of(const char *token, board_io_out_t *entry)
{
    size_t length = strlen(token);
    if (length < 1 || length > BOOT_WORD_MAX) {
        return false;
    }
    for (size_t at = 0; at < length; at++) {
        if (!is_word_symbol(token[at])) {
            return false;
        }
    }
    if (!strcmp(token, "on")) {
        entry->boot = BOARD_IO_OUT_BOOT_ON;
    } else if (!strcmp(token, "restore")) {
        entry->boot = BOARD_IO_OUT_BOOT_RESTORE;
    } else {
        entry->boot_unknown = strcmp(token, "off") != 0;
    }
    return true;
}

#if BOARD_IO_OUT_WS2812_LINKED
/* `ws2812:G[:boot]`, already split: one data pin and no level. */
static bool pixel_parse(char **token, int tokens, board_io_out_t *entry)
{
    entry->kind = BOARD_IO_OUT_PIXEL;
    entry->pin_count = 1;
    entry->level = 1;
    entry->pins[0] = pin_of(token[1]);
    return entry->pins[0] >= 0 && (tokens == 2 || (tokens == 3 && boot_of(token[2], entry)));
}
#endif

/* A relay, an RGB LED or a buzzer, already split: its pins, then the level that switches it on. */
static bool levelled_parse(char **token, int tokens, board_io_out_t *entry)
{
    if (tokens < 3) {
        return false;
    }
    if (!strcmp(token[0], "relay")) {
        entry->kind = BOARD_IO_OUT_RELAY;
        entry->pin_count = 1;
    } else if (!strcmp(token[0], "rgb")) {
        entry->kind = BOARD_IO_OUT_RGB;
        entry->pin_count = 3;
#if BOARD_IO_OUT_BUZZER_LINKED
    } else if (!strcmp(token[0], "buzzer")) {
        entry->kind = BOARD_IO_OUT_BUZZER;
        entry->pin_count = 1;
#endif
    } else {
        return false;
    }
    int level_at = 1 + entry->pin_count;
    if (tokens != level_at + 1 && tokens != level_at + 2) {
        return false;
    }
    for (int slot = 0; slot < entry->pin_count; slot++) {
        entry->pins[slot] = pin_of(token[1 + slot]);
        if (entry->pins[slot] < 0) {
            return false;
        }
    }
    if (strcmp(token[level_at], "0") && strcmp(token[level_at], "1")) {
        return false;
    }
    entry->level = token[level_at][0] - '0';
#if BOARD_IO_OUT_BUZZER_LINKED
    if (entry->kind == BOARD_IO_OUT_BUZZER) {
        return tokens == level_at + 1;   /* no boot word: a buzzer starts silent */
    }
#endif
    return tokens == level_at + 1 || boot_of(token[level_at + 1], entry);
}

/* One item, already cut from the value, into `entry`; false when it is not whole. */
static bool item_parse(char *item, board_io_out_t *entry)
{
    char *token[TOKENS_MAX];
    int tokens = board_io_tokens_split(item, token, TOKENS_MAX);
    memset(entry, 0, sizeof *entry);
#if BOARD_IO_OUT_WS2812_LINKED
    if (tokens >= 2 && !strcmp(token[0], "ws2812")) {
        return pixel_parse(token, tokens, entry);
    }
#endif
    return levelled_parse(token, tokens, entry);
}

/* True when none of the entry's pins is in `used`, which then gains them. */
static bool pins_claimed(const board_io_out_t *entry, uint64_t *used)
{
    for (int slot = 0; slot < entry->pin_count; slot++) {
        uint64_t bit = (uint64_t) 1 << entry->pins[slot];
        if (*used & bit) {
            return false;
        }
        *used |= bit;
    }
    return true;
}

int board_io_out_parse(const char *text, board_io_out_t *entries)
{
    if (!text || strlen(text) >= BOARD_IO_OUT_TEXT) {
        return -1;
    }
    uint64_t used = 0;
    int count = 0, leds = 0, buzzers = 0;
    for (const char *at = text; *at; count++, at += *at == ',') {
        char item[ITEM_TEXT];
        if (count == BOARD_IO_OUT_MAX || !(at = board_io_item_cut(at, item, sizeof item)) || !item_parse(item, &entries[count])
            || !pins_claimed(&entries[count], &used)) {
            return -1;
        }
        leds += BOARD_IO_OUT_IS_LED(entries[count].kind);
#if BOARD_IO_OUT_BUZZER_LINKED
        buzzers += entries[count].kind == BOARD_IO_OUT_BUZZER;
#endif
        if (leds > 1 || buzzers > 1) {
            return -1;
        }
    }
    return count;
}

void board_io_out_name(const board_io_out_t *entries, int index, char name[BOARD_IO_OUT_NAME])
{
    int place = 1;
    for (int earlier = 0; earlier < index; earlier++) {
        place += entries[earlier].kind == entries[index].kind;
    }
    if (BOARD_IO_OUT_IS_LED(entries[index].kind)) {
        strcpy(name, "led");
#if BOARD_IO_OUT_BUZZER_LINKED
    } else if (entries[index].kind == BOARD_IO_OUT_BUZZER) {
        strcpy(name, "buzzer");
#endif
    } else {
        snprintf(name, BOARD_IO_OUT_NAME, "relay%d", place);
    }
}

const char *board_io_out_boot_word(board_io_out_boot_t boot)
{
    return boot == BOARD_IO_OUT_BOOT_ON ? "on" : boot == BOARD_IO_OUT_BOOT_RESTORE ? "restore" : "off";
}
