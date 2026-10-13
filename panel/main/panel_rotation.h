/* @req HW-70 @req UI-18. The one rotation every backend starts: panel_display.c, board_qemu.c, the host board.
 * panel.h's panel_orient_*() read and change it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io_orient.h"
#include "esp_err.h"
#include "lvgl.h"

typedef struct {
    lv_display_t *display;
    int width, height;                  /* the panel's, unturned */
    const char *bus;                    /* board_io_rotation_path()'s */
    board_io_flip_t wiring;
    int degrees, mount;                 /* stored and mounted; invalid ones read as the mount, then 0 */
    const char *rotate_by;
    bool flush_turns;                   /* the flush goes through panel_rotation_flush() */
    bool buffer_kept;                   /* LVGL keeps the draw buffer between frames (FULL): 180 copies too */
    size_t buffer_bytes;                /* one draw buffer: the size of the 90/270 scratch */
    esp_err_t (*controller_turn)(board_io_flip_t flip);   /* NULL: no command channel */
    esp_err_t (*touch_turn)(board_io_flip_t flip);        /* NULL: no touch controller */
    esp_err_t (*register_write)(uint8_t value);           /* MADCTL raw; NULL: none */
    esp_err_t (*store)(int degrees, const char *rotate_by);   /* NULL: nothing persists on this backend */
} panel_rotation_port_t;

/* At boot, once the display and touch are up: applies the stored rotation and logs the line. */
void panel_rotation_start(const panel_rotation_port_t *port);

/* In a flush callback: the pixels to send, and in *landed where; `pixels` and the area itself when nothing turns. */
uint8_t *panel_rotation_flush(const lv_area_t *area, uint8_t *pixels, lv_area_t *landed);
