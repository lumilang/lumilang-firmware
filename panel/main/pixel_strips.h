/* @req HW-95. Square LVGL pixels squeezed onto a panel whose pixels are wider than tall by a scaler that steps in sixteenths
 * (the P4's PPA): arithmetic only, no IDF or LVGL, so panel/test/test_pixel_strips.c builds it with plain cc. */
#pragma once

#include <stdbool.h>

/* Logical columns are cut into strips this wide, each scaled onto whole glass columns, so a strip-aligned area lands on
 * the same columns wherever it is cut. */
#define PIXEL_STRIP_COLUMNS 16

/* The columns LVGL draws so that a pixel is as wide as tall on `physical` columns of pixels `pixel_aspect`/1000 wide. */
int pixel_strips_logical_width(int physical, int pixel_aspect);

/* The glass column strip `strip` starts at; `physical` for the strip past the last. */
int pixel_strips_start(int strip, int logical, int physical);

/* The scale in sixteenths that turns `in` columns into exactly `out`, as the PPA floors it; 0 when none does. */
int pixel_strips_sixteenths(int in, int out);

/* Whether every strip of `logical` columns lands on `physical` ones at a scale the PPA can hit exactly. */
bool pixel_strips_fit(int logical, int physical);

/* The logical column under the centre of glass column `x`. */
int pixel_strips_touch_column(int x, int logical, int physical);
