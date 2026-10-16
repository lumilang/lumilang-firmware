/* @req HW-95. The pixel-aspect mode behind the setup line's `pxby`; pixel_fix.h says what it decides. */
#include "pixel_fix.h"

#include <string.h>

#include "board_io_orient.h"
#include "pixel_strips.h"

#define PIXEL_BYTES 2   /* RGB565 */

static const char *const MODE_WORDS[] = {[PIXEL_FIX_OFF] = "off", [PIXEL_FIX_STRETCH] = "stretch", [PIXEL_FIX_PPA] = "ppa"};

bool pixel_fix_word_valid(const char *word)
{
    if (!word[0] || !strcmp(word, "auto")) {
        return true;
    }
    for (size_t mode = 0; mode < sizeof MODE_WORDS / sizeof MODE_WORDS[0]; mode++) {
        if (!strcmp(word, MODE_WORDS[mode])) {
            return true;
        }
    }
    return false;
}

const char *pixel_fix_name(pixel_fix_mode_t mode)
{
    return MODE_WORDS[mode];
}

pixel_fix_mode_t pixel_fix_resolve(const char *requested, const pixel_fix_panel_t *panel, const char **why)
{
    *why = NULL;
    if (!strcmp(requested, "off")) {
        return PIXEL_FIX_OFF;
    }
    bool explicit_ppa = !strcmp(requested, "ppa");
    bool explicit_mode = explicit_ppa || !strcmp(requested, "stretch");
    if (panel->pixel_aspect < ROW_STRETCH_MIN_ASPECT) {
        *why = explicit_mode ? "aspect" : NULL;
        return PIXEL_FIX_OFF;
    }
    /* A command bus sends 5-7 % more bytes over its limit and cannot fuse the copy into a memcpy. */
    if (strcmp(panel->bus, "rgb") && strcmp(panel->bus, "dsi")) {
        *why = "bus";
        return PIXEL_FIX_OFF;
    }
    if (!panel->partial_buffers) {
        *why = "buffers";
        return PIXEL_FIX_OFF;
    }
    if (!explicit_ppa) {   /* auto stays with the software mode until the PPA's has been seen on glass */
        return PIXEL_FIX_STRETCH;
    }
    if (!PIXEL_FIX_PPA_CHIP) {
        *why = "chip";
        return PIXEL_FIX_STRETCH;
    }
    int logical = pixel_strips_logical_width(panel->width, panel->pixel_aspect);
    if (strcmp(panel->bus, "dsi") || !panel->ppa_copy || !pixel_strips_fit(logical, panel->width)) {
        *why = "ppa";
        return PIXEL_FIX_OFF;
    }
    return PIXEL_FIX_PPA;
}

static bool quarter(const pixel_fix_frame_t *frame)
{
    return frame->degrees % 180 != 0;
}

void pixel_fix_keep_corrections(pixel_fix_frame_t *frame)
{
    if (quarter(frame) && !frame->cpu_turn) {
        frame->rows_drawn = 0;
    }
    if (!frame->copy_turn && frame->degrees != 0 && !(frame->degrees == 180 && !frame->cpu_turn)) {
        frame->columns_drawn = 0;
    }
}

void pixel_fix_drawn_size(const pixel_fix_frame_t *frame, int *width, int *height)
{
    int along_columns = frame->columns_drawn ? frame->columns_drawn : frame->glass_width;
    int along_rows = frame->rows_drawn ? frame->rows_drawn : frame->glass_height;
    *width = quarter(frame) ? along_rows : along_columns;
    *height = quarter(frame) ? along_columns : along_rows;
}

void pixel_fix_touch(const pixel_fix_frame_t *frame, int *x, int *y)
{
    int *along_rows = quarter(frame) ? x : y;
    if (frame->rows_drawn) {
        *along_rows = row_stretch_logical_row(*along_rows, frame->rows_drawn, frame->glass_height);
    }
    int *along_columns = quarter(frame) ? y : x;
    if (PIXEL_FIX_PPA_CHIP && frame->columns_drawn) {
        *along_columns = pixel_strips_touch_column(*along_columns, frame->columns_drawn, frame->glass_width);
    }
}

bool pixel_fix_lines_are_columns(const pixel_fix_frame_t *frame)
{
    return quarter(frame) && frame->cpu_turn && frame->copy_turn;
}

row_stretch_area_t pixel_fix_stretch_area(const pixel_fix_frame_t *frame, int x1, int y1, int x2, int y2)
{
    int width = x2 - x1 + 1, height = y2 - y1 + 1;
    int turn = frame->cpu_turn ? frame->degrees : 0;   /* the controller's turn leaves LVGL's frame upright */
    bool across = quarter(frame), far_end = turn >= 180;   /* far end: the lines land from the glass's last row */
    board_io_area_t at = board_io_area_turned((board_io_area_t) {x1, y1, x2, y2}, turn, frame->glass_width, frame->glass_height);
    return (row_stretch_area_t) {.logical_rows = frame->rows_drawn, .physical_rows = frame->glass_height,
                                 .column_start = at.x1, .column_end = at.x2 + 1,
                                 .first_row = across ? x1 : y1, .row_count = across ? width : height,
                                 .reversed = far_end && !frame->copy_turn, .turned_by_copy = far_end && frame->copy_turn,
                                 .row_bytes = pixel_fix_lines_are_columns(frame) ? PIXEL_BYTES
                                                                                 : (size_t) (across ? height : width) * PIXEL_BYTES};
}
