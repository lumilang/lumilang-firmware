/* @req HW-70 @req UI-18. The one rotation every backend starts: panel_display.c, board_qemu.c, the host board.
 * panel.h's panel_orient_*() read and change it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io_orient.h"
#include "esp_err.h"
#include "lvgl.h"
#include "row_stretch.h"

typedef struct {
    lv_display_t *display;
    int width, height;                  /* the panel's, unturned */
    const char *bus;                    /* board_io_rotation_path()'s */
    board_io_flip_t wiring;
    int degrees, mount;                 /* stored and mounted; invalid ones read as the mount, then 0 */
    const char *rotate_by;
    int squeeze_columns;                /* @req HW-95: the columns LVGL draws at 0 and 180 when the PPA squeezes them; 0: none */
    int stretch_rows;                   /* @req HW-95: the rows LVGL draws at 0 and 180 when the flush stretches them; 0: none */
    bool flush_turns;                   /* the flush goes through panel_rotation_flush() */
    esp_err_t (*copy_turn)(int degrees);   /* @req HW-93. the backend's copy turns the pixels; flush only moves the area */
    bool buffer_kept;                   /* LVGL keeps the draw buffer between frames (FULL): 180 copies too */
    size_t buffer_bytes;                /* one draw buffer: the size of the 90/270 scratch */
    esp_err_t (*controller_turn)(board_io_flip_t flip);   /* NULL: no command channel */
    esp_err_t (*touch_turn)(board_io_flip_t flip);        /* NULL: no touch controller */
    esp_err_t (*register_write)(uint8_t value);           /* MADCTL raw; NULL: none */
    esp_err_t (*store)(int degrees, const char *rotate_by);   /* NULL: nothing persists on this backend */
} panel_rotation_port_t;

/* At boot, once the display and touch are up: applies the stored rotation and logs the line. */
void panel_rotation_start(const panel_rotation_port_t *port);

/* In a flush callback: the pixels to send, and in *landed where; `pixels` and the area itself when nothing turns,
 * or when copy_turn turns them. */
uint8_t *panel_rotation_flush(const lv_area_t *area, uint8_t *pixels, lv_area_t *landed);

/* @req HW-95. The rows LVGL draws now when the flush stretches them (0 and 180 degrees); 0 when it does not. */
int panel_rotation_stretch_rows(void);

/* @req HW-95. The columns LVGL draws now when the PPA squeezes them onto the glass's, else 0. */
int panel_rotation_squeeze_columns(void);

/* @req HW-95. The logical column under glass column `x`. */
int panel_rotation_touch_column(int x);

/* @req HW-95. A flush callback while rows are stretched: the area to the glass through `draw`, returning the calls made;
 * 0, and nothing drawn, when rows are not stretched. */
int panel_rotation_flush_rows(const lv_area_t *area, uint8_t *pixels, row_stretch_draw_t draw, void *context);

/* @req HW-95. How many draw calls panel_rotation_flush_rows() makes for `area`; the flush counts completions by it. */
int panel_rotation_stretch_calls(const lv_area_t *area);

/* @req HW-95. The logical row under a touch at glass row `y`; `y` when rows are not stretched. */
int panel_rotation_touch_row(int y);
