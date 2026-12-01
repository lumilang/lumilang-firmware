/* @req HW-70. Rotation arithmetic, IDF-free so plain cc tests it (test/test_board_io_orient.c). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A wiring triple in esp_lcd_touch's order: mirror against the raw maxima, then swap. */
typedef struct {
    bool swap_xy, mirror_x, mirror_y;
} board_io_flip_t;

/* Inclusive corners, as LVGL's areas. */
typedef struct {
    int x1, y1, x2, y2;
} board_io_area_t;

typedef struct board_io_orientation {
    int degrees, mount;
    const char *path, *reason;   /* board_io_rotation_route()'s */
    board_io_flip_t touch;
} board_io_orientation_t;

/* 0, 90, 180 or 270. */
bool board_io_rotation_valid(int degrees);

/* `flip`, then the result turned `degrees` clockwise (any multiple of 90, negative too). */
board_io_flip_t board_io_flip_turned(board_io_flip_t flip, int degrees);

/* @req HW-191. The triple of a touch that reads upright at `mount`, while the picture is shown at `degrees`: the picture's
 * `wiring` with the bits of `flipped` (the touch-only keys) turned over, then turned by mount - degrees. */
board_io_flip_t board_io_touch_flip(board_io_flip_t wiring, board_io_flip_t flipped, int mount, int degrees);

/* @req HW-191. True where the controller's x axis runs along the panel's height: its triple swaps, or the mount is a quarter
 * turn, but not both. These are the maxima's frame, before the swap. */
bool board_io_touch_across(bool touch_swap_axes, int mount);

/* @req HW-191. Where the panel reads the controller's own point (x, y) once the touch-only keys hold `flipped`: esp_lcd_touch's
 * mirror against the maxima that board_io_touch_across() frames, then its swap. The maxima are open_touch()'s. */
void board_io_touch_read(board_io_flip_t wiring, board_io_flip_t flipped, int mount, int degrees, int width, int height, int *x, int *y);

/* Where `area` of the picture shown at `degrees` lands on the width x height panel. */
board_io_area_t board_io_area_turned(board_io_area_t area, int degrees, int width, int height);

/* The area's width x height RGB565 pixels as they land, into `target`, which must not overlap `source`;
 * 180 with `target` NULL reverses `source` in place. */
void board_io_pixels_turned(uint16_t *source, uint16_t *target, int width, int height, int degrees);

/* What a backend can turn with: a command channel, its own flush, a PPA copy (@req HW-70). */
typedef struct {
    bool controller, flush, ppa;
    bool mirrors_only;   /* the command channel cannot swap axes (an ST7701 on rgb) */
} board_io_turners_t;

/* "controller", "cpu" or "ppa" for a bus ("spi", "i80", "qspi", "rgb", "dsi", "epd"), a choice ("auto", "controller",
 * "cpu", "ppa", or "" for auto) and whether the PPA copies; *reason says why, for the log line. */
const char *board_io_rotation_path(const char *bus, const char *choice, bool ppa_copies, const char **reason);

/* board_io_rotation_path() as a backend can carry it: auto on rgb takes a command channel there is; "controller" falls to
 * "cpu" without one, or where the turn `swaps` axes and the channel only mirrors; "cpu" is NULL, *reason saying why,
 * where the flush cannot turn either. */
const char *board_io_rotation_route(const char *bus, const char *choice, board_io_turners_t turners, bool swaps,
                                    const char **reason);

/* "bus", "ppa" or "controller" where `path` is not what `choice` asked for, else NULL: up/device's rotate_why. */
const char *board_io_rotation_why(const char *bus, const char *choice, const char *path);

/* The choices that route to themselves, comma-joined with "auto" first, into `out`; empty where nothing turns. */
void board_io_rotation_modes(const char *bus, board_io_turners_t turners, char *out, size_t size);

/* @req HW-93. WORKAROUND(esp-idf#19096): true where a quarter-turned RGB565 PPA job landing width x height can lose its end event: the last of its 2D-DMA units (64 pixels by 16 rows) holds no more than the FIFO, 1536 bits, or it is 7 pixels wide over 48 rows -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
bool board_io_ppa_may_lose_end(int landed_width, int landed_height);

/* @req HW-93. A part of a landed area, in the area's own pixels. */
typedef struct {
    int x, y, width, height;
} board_io_block_t;

enum { BOARD_IO_PPA_BLOCKS_MAX = 4 };

/* @req HW-93. WORKAROUND(esp-idf#19096): the landed area as at most BOARD_IO_PPA_BLOCKS_MAX blocks none of which may lose its end, into `blocks`; their count, 1 where the area is safe whole, 0 where no plan covers it -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
int board_io_ppa_blocks(int landed_width, int landed_height, board_io_block_t *blocks);

/* @req HW-93. Where the source pixels of the landed block sit, for an area landing width x height turned clockwise by `degrees`. */
board_io_block_t board_io_block_source(board_io_block_t landed, int landed_width, int landed_height, int degrees);

/* @req HW-93. Row `glass_y` of the landed area turned clockwise by `degrees`, into `glass` (landed_width pixels): LVGL's
 * pixels start at `source`, `stride` pixels apart. Whole rows in glass order, so the writes are sequential. */
void board_io_turn_row(uint16_t *glass, const uint16_t *source, int stride, int landed_width, int landed_height, int glass_y,
                       int degrees);

/* The one orientation line the panel logs at boot and at every change; snprintf's return. */
int board_io_orientation_line(char *out, size_t size, const board_io_orientation_t *orientation);
