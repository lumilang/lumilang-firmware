#pragma once
/* Argument parsing for a capability's module-facing bridge (cap_i2c_wasm.h, cap_uart_wasm.h): not a capability call,
 * so not on cap_wasm's surface. Header-only. @req PLG-104 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A digit's value in `base` (10 or 16), or -1. */
static inline int cap_wasm_digit(char character, int base)
{
    int lower = character | 0x20;
    if (character >= '0' && character <= '9') return character - '0';
    return base == 16 && lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

/* One integer at `text`, decimal (signed) or 0x-hex, ending at a space or the end; past it, or NULL. */
static inline const char *cap_wasm_number(const char *text, int32_t *out)
{
    int base = text[0] == '0' && (text[1] == 'x' || text[1] == 'X') ? 16 : 10;
    bool negative = base == 10 && *text == '-';
    text += base == 16 ? 2 : negative;
    const char *start = text;
    int64_t value = 0;
    for (; *text && *text != ' '; text++) {
        int digit = cap_wasm_digit(*text, base);
        if (digit < 0 || (value = value * base + digit) > INT32_MAX) return NULL;
    }
    *out = (int32_t) (negative ? -value : value);
    return text == start ? NULL : text;
}

/* A CAP_WASM_HOST_SI verb's numeric arguments, "12 0x44 6": exactly `count` integers separated by spaces, into
 * `out`. False on anything else, so a malformed call is refused rather than half-read. */
static inline bool cap_wasm_numbers(const char *text, int32_t *out, size_t count)
{
    for (size_t field = 0; text && field < count; field++) {
        while (*text == ' ') text++;
        text = cap_wasm_number(text, &out[field]);
    }
    while (text && *text == ' ') text++;
    return text && !*text;
}
