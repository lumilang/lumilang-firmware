#pragma once
/* @req PLG-170. Hex text to bytes and bytes to hex text: the one copy every reader and writer of hex calls. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A hex digit's value (either case), or -1. */
int hex_nibble(char character);

/* %XX escapes decoded in place; false for a % without two hex digits and for %00. */
bool percent_decode(char *text);

/* Exactly 2 * out_length hex characters into out; false on any other length or character. */
bool hex_decode_case(const char *hex, size_t hex_length, uint8_t *out, size_t out_length, bool lowercase_only);

/* Either case. */
static inline bool hex_decode(const char *hex, size_t hex_length, uint8_t *out, size_t out_length)
{
    return hex_decode_case(hex, hex_length, out, out_length, false);
}

/* Lowercase only: a signature or digest that is compared as text elsewhere stays one spelling. */
static inline bool hex_decode_lowercase(const char *hex, size_t hex_length, uint8_t *out, size_t out_length)
{
    return hex_decode_case(hex, hex_length, out, out_length, true);
}

/* Lowercase hex of count bytes; writes 2 * count + 1 bytes, the last a NUL. */
void hex_encode(const uint8_t *bytes, size_t count, char *out);

/* hex_encode into an array, refusing at compile time a pointer or an array too small. */
#define HEX_ENCODE(bytes, count, out)                                                                          \
    do {                                                                                                       \
        _Static_assert(!__builtin_types_compatible_p(__typeof__(out), __typeof__(&(out)[0])), "out is an array"); \
        _Static_assert(sizeof(out) >= 2 * (size_t) (count) + 1, "out holds 2 * count + 1 bytes");               \
        hex_encode((bytes), (count), (out));                                                                   \
    } while (0)
