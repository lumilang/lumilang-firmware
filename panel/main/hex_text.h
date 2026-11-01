#pragma once
/* Hex text to bytes, either case; shared by the setup verbs and the loader order. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A hex digit's value, or -1. */
int hex_nibble(char character);

/* Exactly 2 * out_length hex characters into out; false on any other length or character. */
bool hex_decode(const char *hex, size_t hex_length, uint8_t *out, size_t out_length);
