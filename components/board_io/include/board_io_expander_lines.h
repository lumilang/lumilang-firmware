/* @req HW-67 @req HW-152. A panel's reset, power and backlight lines behind an IO expander, driven alike by the panel and the probe. */
#pragma once

#include <stdbool.h>

#include "board_io.h"
#include "board_io_expander.h"
#include "board_io_power.h"
#include "board_io_st7701.h"
#include "esp_err.h"

typedef struct {
    char chip[16];                                /* "" none */
    int  address;
    int  bus[2];                                  /* sda, scl */
    int  pins[BOARD_IO_EXPANDER_ROLE_COUNT];      /* an expander pin per role, -1 none */
    int  low, pull_up;                            /* a bit per role: active low, released to the chip's pull-up */
    char holds[BOARD_IO_HOLD_TEXT];               /* exhold= */
    board_io_expander_hold_t charge[BOARD_IO_HOLD_MAX];   /* chg=, already refused for a pin the board does not mark (HW-67) */
    int  charge_count;
    int  touch_interrupt, touch_address;          /* a GT911 behind the touch reset latches its address from this GPIO; -1 none */
#if BOARD_IO_ST7701_MIXED_BUS
    int  init_gpio[3];                            /* @req HW-201: cs, sck, sda of an ST7701 init line on a GPIO; -1 on the expander or none */
#endif
} board_io_expander_wiring_t;

/* The chip opened, the backlight dark, the holds driven, the panel powered and reset. Nothing to do for a wiring without a chip.
 * An expander with no driver here is refused, said. Starts afresh when one is already up. */
esp_err_t board_io_expander_lines_start(const board_io_expander_wiring_t *wiring);
/* `role` driven to its active level when `on`, else the other; false when the board routes it through no expander. */
bool board_io_expander_lines_role(board_io_expander_role_t role, bool on);
/* The line's own chip, for a controller whose init bus sits on it (HW-89); NULL when none is up. */
board_io_expander_handle_t board_io_expander_lines_chip(void);
/* @req HW-89 @req HW-201. The ST7701 3-wire bus with at least one line on the chip that is up and each other on init_gpio;
 * NULL when the wiring lacks a line or mixes the two in an image without CONFIG_BOARD_IO_ST7701_MIXED_BUS. */
const st7701_port_t *board_io_expander_lines_init_port(void);
/* The wiring the chip came up on, for a touch part that may share its bus; NULL when none is up. */
const board_io_expander_wiring_t *board_io_expander_lines_wiring(void);
#if BOARD_IO_EXPANDER_HELPER
/* @req HW-161. Whether the backlight is a line that dims (the STC8H1K28 helper's), and `level` (0 dark, 1-100) shown on it; false
 * when it is not, so the caller switches it. */
bool board_io_expander_lines_dims(void);
bool board_io_expander_lines_dim(int level);
#endif
/* Backlight and power off, the chips and their bus closed. The panel never calls it; the probe does between steps. */
void board_io_expander_lines_stop(void);
