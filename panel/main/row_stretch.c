/* @req HW-95. The row map behind the software pixel-aspect correction; row_stretch.h says what it is for. */
#include "row_stretch.h"

int row_stretch_logical_rows(int physical_rows, int pixel_aspect)
{
    if (physical_rows <= 0 || pixel_aspect < ROW_STRETCH_MIN_ASPECT) {
        return physical_rows;
    }
    return (int) (((int64_t) physical_rows * 1000 + pixel_aspect / 2) / pixel_aspect);
}

int row_stretch_first_row(int logical_row, int logical_rows, int physical_rows)
{
    return (int) (((int64_t) logical_row * physical_rows + logical_rows - 1) / logical_rows);
}

int row_stretch_logical_row(int physical_row, int logical_rows, int physical_rows)
{
    int row = (int) ((int64_t) physical_row * logical_rows / physical_rows);
    return row < 0 ? 0 : row >= logical_rows ? logical_rows - 1 : row;
}

/* The logical row held at buffer row `index`, and how many glass rows it covers. */
static int row_at(const row_stretch_area_t *area, int index, int *covers)
{
    int row = area->reversed ? area->first_row + area->row_count - 1 - index : area->first_row + index;
    *covers = row_stretch_first_row(row + 1, area->logical_rows, area->physical_rows) -
              row_stretch_first_row(row, area->logical_rows, area->physical_rows);
    return row;
}

int row_stretch_emit(const row_stretch_area_t *area, const uint8_t *pixels, row_stretch_draw_t draw, void *context)
{
    int glass = area->reversed ? area->physical_rows - row_stretch_first_row(area->first_row + area->row_count,
                                                                             area->logical_rows, area->physical_rows)
                               : row_stretch_first_row(area->first_row, area->logical_rows, area->physical_rows);
    int calls = 0, run_start = 0, run_glass = glass;
    for (int index = 0; index <= area->row_count; index++) {
        int covers = 1;
        if (index < area->row_count) {
            row_at(area, index, &covers);
        }
        if (covers == 1 && index < area->row_count) {
            continue;
        }
        if (index > run_start) {   /* the rows that landed once, up to this one */
            calls++;
            draw(context, area->column_start, run_glass, area->column_end, run_glass + index - run_start,
                 pixels + (size_t) run_start * area->row_bytes);
            run_glass += index - run_start;
        }
        if (index < area->row_count) {   /* a row that lands twice */
            for (int copy = 0; copy < covers; copy++) {
                calls++;
                draw(context, area->column_start, run_glass + copy, area->column_end, run_glass + copy + 1,
                     pixels + (size_t) index * area->row_bytes);
            }
            run_glass += covers;
        }
        run_start = index + 1;
    }
    return calls;
}
