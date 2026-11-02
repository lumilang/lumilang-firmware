/* Text helpers the setup-line value parsers share: comma-separated items, the colon-separated tokens of each, and hex
 * digits. Portable C. */
#pragma once

#include <string.h>

/* `item`'s tokens, cut in place with empty ones kept; the count, or -1 past `most`. */
static inline int board_io_tokens_split(char *item, char **token, int most)
{
    int tokens = 0;
    for (char *at = item;; at++) {
        if (tokens == most) {
            return -1;
        }
        token[tokens++] = at;
        at = strchr(at, ':');
        if (!at) {
            return tokens;
        }
        *at = '\0';
    }
}

/* The item at `at` copied into `item`: where the value goes on (its comma or its end), or NULL for an empty item, one that
 * does not fit `size`, or a comma that ends the value. */
static inline const char *board_io_item_cut(const char *at, char *item, size_t size)
{
    size_t length = strcspn(at, ",");
    if (length == 0 || length >= size || (at[length] == ',' && !at[length + 1])) {
        return NULL;
    }
    memcpy(item, at, length);
    item[length] = '\0';
    return at + length;
}

/* A hex digit's value, either case, or -1. */
static inline int board_io_hex_digit(char digit)
{
    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    digit = (char) (digit | 0x20);
    return digit >= 'a' && digit <= 'f' ? digit - 'a' + 10 : -1;
}
