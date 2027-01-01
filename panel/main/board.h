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
#ifndef BOARD_LCD_H_RES                 /* @req HW-32: a board target's `sim` block overrides these */
#define BOARD_LCD_H_RES 320
#endif
#ifndef BOARD_LCD_V_RES
#define BOARD_LCD_V_RES 240
#endif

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
#ifndef BOARD_DIAGONAL_MM
#define BOARD_DIAGONAL_MM 61
#endif
#ifndef BOARD_WIDTH_MM                  /* 0: the diagonal decides */
#define BOARD_WIDTH_MM 0
#endif

/* The bench is rect: its corners exist. A round board's target sets
 * BOARD_SHAPE_ROUND so a document lays out (and is admitted) as it would on
 * that glass; the corners are still drawn, so pixels are judged on the board. */
#ifndef BOARD_SHAPE_ROUND
#define BOARD_SHAPE_ROUND 0
#endif

/* Bring up the panel and register it with LVGL. */
esp_err_t board_display_init(lv_display_t **out_disp);

/* Bring up the pointer and hand its reads to LumiLang (lumilang_pointer_start). */
esp_err_t board_touch_init(void);

/* Pointer state, written by whichever touch source the board provides and
 * read by LVGL on its own task. Plain scalars, single writer, single
 * reader — no lock needed. */
typedef struct {
    volatile int32_t x;
    volatile int32_t y;
    volatile bool    pressed;
} board_pointer_t;

extern board_pointer_t g_board_pointer;

/* @req HW-33. A board key, active low: set up as an input with its pull-up, then read; true while held. */
esp_err_t board_key_init(int gpio);
bool board_key_held(int gpio);

/* @req HW-42. The board's rotary encoder on GPIOs `a` and `b`, `edges` changes a click (knob.h), its pull-ups on; then the
 * clicks since the last call, clockwise above 0. Left out of an image class none of whose boards has one (PANEL_KNOB). */
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && !CONFIG_PANEL_KNOB
#define BOARD_KNOB 0
#else
#define BOARD_KNOB 1
#endif
esp_err_t board_knob_open(int a, int b, int edges);
int board_knob_clicks(void);
