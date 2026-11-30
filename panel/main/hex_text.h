#pragma once
/* Hex text to bytes, either case; shared by the setup verbs, the setup page and the loader order. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A hex digit's value, or -1. */
int hex_nibble(char character);

/* %XX escapes decoded in place; false for a % without two hex digits and for %00. */
bool percent_decode(char *text);

/* Exactly 2 * out_length hex characters into out; false on any other length or character. */
bool hex_decode(const char *hex, size_t hex_length, uint8_t *out, size_t out_length);
