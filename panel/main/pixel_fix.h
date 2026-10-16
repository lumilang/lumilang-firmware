/* @req HW-95. Which pixel-aspect correction a panel runs, from what the line asked for and what the panel is.
 * Pure and IDF-free. */
#pragma once

#include <stdbool.h>

#include "row_stretch.h"

/* Whether this chip has the PPA the `ppa` mode squeezes with: only the P4 does, and only its image carries pixel_strips.c.
 * A host build has it unless a test says otherwise. */
#ifndef PIXEL_FIX_PPA_CHIP
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#ifdef CONFIG_IDF_TARGET_ESP32P4
#define PIXEL_FIX_PPA_CHIP 1
#else
#define PIXEL_FIX_PPA_CHIP 0
#endif
#else
#define PIXEL_FIX_PPA_CHIP 1
#endif
#endif

typedef enum { PIXEL_FIX_OFF, PIXEL_FIX_STRETCH, PIXEL_FIX_PPA } pixel_fix_mode_t;

/* The `pxby` words the setup line takes: "" and "auto" are the same. */
bool pixel_fix_word_valid(const char *word);

/* Steady facts of the panel: its bus ("rgb", "dsi", ...), `pxa`, its columns, whether LVGL renders into partial
 * buffers and whether the DSI copy has a PPA client to squeeze with. */
typedef struct {
    const char *bus;
    int pixel_aspect;
    int width;
    bool partial_buffers;
    bool ppa_copy;
} pixel_fix_panel_t;

/* The mode `requested` comes to on `panel`. *why is NULL when it is what was asked for (or a square panel left
 * alone), else the reason it is not: "bus", "buffers", "aspect", "ppa" (none to squeeze with, or strips that do not fit)
 * or "chip" (`ppa` asked on a chip without a PPA: it stretches). */
pixel_fix_mode_t pixel_fix_resolve(const char *requested, const pixel_fix_panel_t *panel, const char **why);

const char *pixel_fix_name(pixel_fix_mode_t mode);

/* The glass as LVGL's drawing meets it at one turn: what the flush and the touch need, whatever the rotation. */
typedef struct {
    int degrees;                   /* clockwise: 0, 90, 180 or 270 */
    int glass_width, glass_height;
    int rows_drawn;                /* the lines LVGL draws along the glass's rows when stretched, else 0 */
    int columns_drawn;             /* the lines LVGL draws along the glass's columns when squeezed, else 0 */
    bool cpu_turn;                 /* the flush turns the pixels (path cpu); else LVGL's frame is the glass's */
    bool copy_turn;                /* ... and the backend's copy does it, not the CPU */
} pixel_fix_frame_t;

/* Drops the lines `frame` asks for where its turn's path cannot make them: rows are stretched at a quarter turn only
 * where the flush turns the pixels, and the PPA's strips only where the PPA turns them or nothing does. */
void pixel_fix_keep_corrections(pixel_fix_frame_t *frame);

/* The size LVGL draws: a quarter turn puts the glass's rows along the width. */
void pixel_fix_drawn_size(const pixel_fix_frame_t *frame, int *width, int *height);

/* The point LVGL sees for a touch at (*x, *y), counted in the glass's pixels as drawn turned, in place. */
void pixel_fix_touch(const pixel_fix_frame_t *frame, int *x, int *y);

/* Whether a stretched area's lines are LVGL's columns, which the backend's copy turns: a line's pixels are 2 bytes apart. */
bool pixel_fix_lines_are_columns(const pixel_fix_frame_t *frame);

/* The stretched area of LVGL's (ends inclusive) as the flush hands it to row_stretch_emit(): its lines are the logical
 * rows at 0 and 180 and the logical columns at 90 and 270, landing on the glass's rows. */
row_stretch_area_t pixel_fix_stretch_area(const pixel_fix_frame_t *frame, int x1, int y1, int x2, int y2);
