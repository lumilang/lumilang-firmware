/* @req HW-180. A backlight that dims: the duty a level means, and the LEDC half that drives the pin. The duty is IDF-free,
 * so plain cc tests it. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BOARD_IO_BACKLIGHT_LEVEL_MIN 1
#define BOARD_IO_BACKLIGHT_LEVEL_MAX 100
#define BOARD_IO_BACKLIGHT_BITS 10             /* the timer's resolution: full light is a duty of 1 << this */
#define BOARD_IO_BACKLIGHT_FLOOR_PERCENT 10    /* the light at level 1, so no level leaves the glass dark */
#define BOARD_IO_BACKLIGHT_RATE_MIN 100       /* hertz */
#define BOARD_IO_BACKLIGHT_RATE_MAX 40000     /* hertz */

/* Whether `rate` (hertz) is one the board file may state; 0 is no PWM and is not one. */
bool board_io_backlight_rate_ok(int rate);

/* The LEDC duty for `level` (1-100, linear from the floor to full), inverted in software for an active-low pin. A level
 * below 1 is off and holds the pin at its off level: duty 0 for active high, full for active low. */
uint32_t board_io_backlight_duty(int level, bool active_low);

/* The pin under LEDC timer 0, channel 0, at `rate`, off. False leaves the pin as it was (the caller keeps its switch). */
bool board_io_backlight_start(int pin, int rate, bool active_low);

/* Shows `level` (0 is off) on the pin board_io_backlight_start() took. */
void board_io_backlight_show(int level);
