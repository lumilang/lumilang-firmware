#pragma once
/* @req PLG-21 */
#include <stdbool.h>
#include <stdint.h>

/* Write `w`x`h` 8-bit RGB (3 bytes per pixel, top row first) to `path`. */
bool png_write_rgb(const char *path, const uint8_t *rgb, int w, int h);
