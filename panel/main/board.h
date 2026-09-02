/*
 * Board abstraction.
 *
 * Everything above this header (ui/) is portable application code. Only the
 * board_*.c implementations know whether the pixels land in a QEMU virtual
 * framebuffer or on a real Waveshare SPI panel, and whether a touch point
 * comes from a CST816S over I2C or from the simulator's control channel.
 */
#pragma once

#include "esp_err.h"
#include "lvgl.h"

/* Panel geometry. Retarget the whole project by changing these two values
 * (and the panel driver in the matching board_*.c). */
#define BOARD_LCD_H_RES 320
#define BOARD_LCD_V_RES 240

/* The diagonal in millimetres, which is what turns the pixels above into a
 * density a finger cares about. 61 mm is 2.4 inches: the bench stands in for
 * the small board, so that a target sized in millimetres comes out the same
 * number of pixels in the emulator as it does on the hardware being emulated.
 * Retargeting the panel means changing this alongside the resolution - a
 * geometry without a size is a density nobody can compute.
 *
 * This is the bench's own number and the only place one is written by hand.
 * A real board's physics are board data, not a constant: a board file states
 * panel.shape and either panel.width_mm/height_mm or panel.diagonal_mm, and
 * they reach panel_config_t through tools/boardgen.py and the probe's
 * handover. 61 here is the rounded 60.96 that boards/dis03024h.yml records
 * for the 2.4" board this bench imitates. @req HW-11 */
#define BOARD_DIAGONAL_MM 61

/* There is deliberately no BOARD_SHAPE beside it. An emulated framebuffer is
 * a rectangle and the bench cannot imitate a round one - the corners are
 * missing on the glass, not in the buffer - so lumilang.c's own "rect" default
 * is the honest answer here, and a round layout is looked at through the host
 * harness's `--shape round` or on the panel itself. */

/* Bring up the panel and register it with LVGL. */
esp_err_t board_display_init(lv_display_t **out_disp);

/* Bring up the pointer input device and register it with LVGL. */
esp_err_t board_touch_init(lv_indev_t **out_indev);

/* Pointer state, written by whichever touch source the board provides and
 * read by LVGL on its own task. Plain scalars, single writer, single
 * reader — no lock needed. */
typedef struct {
    volatile int32_t x;
    volatile int32_t y;
    volatile bool    pressed;
} board_pointer_t;

extern board_pointer_t g_board_pointer;
