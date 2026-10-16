/* @req HW-95. The pixel-aspect mode behind the setup line's `pxby`; pixel_fix.h says what it decides. */
#include "pixel_fix.h"

#include <string.h>

#if PIXEL_FIX_PPA_CHIP
#include "pixel_strips.h"
#endif

#define PIXEL_BYTES 2   /* RGB565 */

bool pixel_fix_word_valid(const char *word)
{
    return !strcmp(word, "") || !strcmp(word, "auto") || !strcmp(word, "off") || !strcmp(word, "stretch") ||
           !strcmp(word, "ppa");
}

const char *pixel_fix_name(pixel_fix_mode_t mode)
{
    return mode == PIXEL_FIX_STRETCH ? "stretch" : mode == PIXEL_FIX_PPA ? "ppa" : "off";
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
#if !PIXEL_FIX_PPA_CHIP
    *why = "chip";
    return PIXEL_FIX_STRETCH;
#else
    int logical = pixel_strips_logical_width(panel->width, panel->pixel_aspect);
    if (strcmp(panel->bus, "dsi") || !panel->ppa_copy || !pixel_strips_fit(logical, panel->width)) {
        *why = "ppa";
        return PIXEL_FIX_OFF;
    }
    return PIXEL_FIX_PPA;
#endif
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
#if PIXEL_FIX_PPA_CHIP
    int *along_columns = quarter(frame) ? y : x;
    if (frame->columns_drawn) {
        *along_columns = pixel_strips_touch_column(*along_columns, frame->columns_drawn, frame->glass_width);
    }
#endif
}

bool pixel_fix_lines_are_columns(const pixel_fix_frame_t *frame)
{
    return quarter(frame) && frame->cpu_turn && frame->copy_turn;
}

row_stretch_area_t pixel_fix_stretch_area(const pixel_fix_frame_t *frame, int x1, int y1, int x2, int y2)
{
    int width = x2 - x1 + 1, height = y2 - y1 + 1, glass = frame->glass_width;
    int turn = frame->cpu_turn ? frame->degrees : 0;   /* the controller's turn leaves LVGL's frame upright */
    bool far_end = turn >= 180;   /* the lines land from the glass's last row */
    row_stretch_area_t area = {.logical_rows = frame->rows_drawn, .physical_rows = frame->glass_height,
                               .first_row = quarter(frame) ? x1 : y1, .row_count = quarter(frame) ? width : height,
                               .reversed = frame->cpu_turn && !frame->copy_turn && far_end,
                               .turned_by_copy = frame->cpu_turn && frame->copy_turn && far_end,
                               .row_bytes = (size_t) (quarter(frame) ? height : width) * PIXEL_BYTES};
    switch (turn) {
    case 90:
        area.column_start = glass - 1 - y2, area.column_end = glass - y1;
        break;
    case 180:
        area.column_start = glass - 1 - x2, area.column_end = glass - x1;
        break;
    case 270:
        area.column_start = y1, area.column_end = y2 + 1;
        break;
    default:
        area.column_start = x1, area.column_end = x2 + 1;
    }
    if (pixel_fix_lines_are_columns(frame)) {
        area.row_bytes = PIXEL_BYTES;
    }
    return area;
}
