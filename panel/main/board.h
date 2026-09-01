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
