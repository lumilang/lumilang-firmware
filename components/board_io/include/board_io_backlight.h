/* @req HW-180 @req HW-198. A backlight that dims: how the light is driven, the duty a level means, and the LEDC half that
 * drives the pin. All but the two *_start/_send halves is IDF-free, so plain cc tests it. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_io.h"

#define BOARD_IO_BACKLIGHT_LEVEL_MIN 1
#define BOARD_IO_BACKLIGHT_LEVEL_MAX 100
#define BOARD_IO_BACKLIGHT_BITS 10             /* the timer's resolution: full light is a duty of 1 << this */
#define BOARD_IO_BACKLIGHT_FLOOR_PERCENT 10    /* the light at level 1, so no level leaves the glass dark */
#define BOARD_IO_BACKLIGHT_RATE_MIN 100       /* hertz */
#define BOARD_IO_BACKLIGHT_RATE_MAX 40000     /* hertz */

/* How the light is driven, from what the controller and the wiring say. Only PWM and COMMAND dim. */
typedef enum {
    BOARD_IO_BACKLIGHT_NONE,       /* no light this firmware drives: e-paper, or a backlight with no pin */
    BOARD_IO_BACKLIGHT_SWITCH,     /* a GPIO without a rate, or an expander line: on and off only */
    BOARD_IO_BACKLIGHT_PWM,        /* a GPIO under LEDC at a stated rate */
    BOARD_IO_BACKLIGHT_COMMAND,    /* an emissive controller's own brightness register: no backlight to wire */
} board_io_backlight_path_t;

typedef struct {
    board_io_panel_kind_t kind;
    int                   pin;         /* the backlight GPIO, -1 for none */
    bool                  expander;    /* the backlight is a line of the board's I/O expander */
    int                   pwm_hz;      /* the stated rate, 0 for none */
} board_io_backlight_wiring_t;

/* An AMOLED controller (SH8601, CO5300): the pixels are the light, so there is no backlight to wire. */
bool board_io_backlight_emissive(board_io_panel_kind_t kind);

/* The path for `wiring`. An emissive controller dims by command whatever the pin and rate say; an expander line never
 * dims; a GPIO dims once a rate is stated. */
board_io_backlight_path_t board_io_backlight_path(const board_io_backlight_wiring_t *wiring);

/* Whether the sheet may offer a level: PWM and COMMAND dim, the rest only switch or have no light. */
bool board_io_backlight_dims(board_io_backlight_path_t path);

/* The value MIPI DCS 0x51 (Write Display Brightness) takes for `level`: 0 for off, 255 at 100. */
uint8_t board_io_backlight_command_value(int level);

/* Whether `rate` (hertz) is one the board file may state; 0 is no PWM and is not one. */
bool board_io_backlight_rate_ok(int rate);

/* The LEDC duty for `level` (1-100, linear from the floor to full), inverted in software for an active-low pin. A level
 * below 1 is off and holds the pin at its off level: duty 0 for active high, full for active low. */
uint32_t board_io_backlight_duty(int level, bool active_low);

/* The pin under LEDC timer 0, channel 0, at `rate`, off. False leaves the pin as it was (the caller keeps its switch). */
bool board_io_backlight_start(int pin, int rate, bool active_low);

/* Shows `level` (0 is off) on the pin board_io_backlight_start() took. */
void board_io_backlight_show(int level);

/* Sends `level` as 0x51 over a QSPI panel IO (an esp_lcd_panel_io_handle_t), packed as the SH8601 and CO5300 drivers pack a command. */
bool board_io_backlight_command_send(void *panel_io, int level);
