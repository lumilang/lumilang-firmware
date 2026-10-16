/* @req HW-95. The row map behind the software pixel-aspect correction; row_stretch.h says what it is for. */
#include "row_stretch.h"

/* int, not int64_t: a 32-bit target divides 64 bits in libgcc, per row of every flush; panels stay under 4096 lines. */

int row_stretch_logical_rows(int physical_rows, int pixel_aspect)
{
    if (physical_rows <= 0 || pixel_aspect < ROW_STRETCH_MIN_ASPECT) {
        return physical_rows;
    }
    return (physical_rows * 1000 + pixel_aspect / 2) / pixel_aspect;
}

int row_stretch_first_row(int logical_row, int logical_rows, int physical_rows)
{
    return (logical_row * physical_rows + logical_rows - 1) / logical_rows;
}

int row_stretch_logical_row(int physical_row, int logical_rows, int physical_rows)
{
    int row = physical_row * logical_rows / physical_rows;
    return row < 0 ? 0 : row >= logical_rows ? logical_rows - 1 : row;
}

/* The logical row held at buffer row `index`. */
static int row_at(const row_stretch_area_t *area, int index)
{
    return area->reversed ? area->first_row + area->row_count - 1 - index : area->first_row + index;
}

static int covers(const row_stretch_area_t *area, int row)
{
    return row_stretch_first_row(row + 1, area->logical_rows, area->physical_rows) -
           row_stretch_first_row(row, area->logical_rows, area->physical_rows);
}

/* Where `rows` glass rows that start `upright_first` down the upright glass land: from the far end when the pixels or
 * the copy are turned. */
static int landing(const row_stretch_area_t *area, int upright_first, int rows)
{
    bool far_end = area->reversed || area->turned_by_copy;
    return far_end ? area->physical_rows - upright_first - rows : upright_first;
}

static void put(const row_stretch_area_t *area, const uint8_t *pixels, row_stretch_draw_t draw, void *context, int index,
                int first_upright, int rows)
{
    if (draw) {
        int y = landing(area, first_upright, rows);
        draw(context, area->column_start, y, area->column_end, y + rows, pixels + (size_t) index * area->row_bytes);
    }
}

int row_stretch_emit(const row_stretch_area_t *area, const uint8_t *pixels, row_stretch_draw_t draw, void *context)
{
    int calls = 0, run_start = 0;
    for (int index = 0; index <= area->row_count; index++) {
        int copies = index < area->row_count ? covers(area, row_at(area, index)) : 0;
        if (copies == 1) {
            continue;
        }
        if (index > run_start) {   /* the rows that land once, up to this one */
            int lowest = area->reversed ? row_at(area, index - 1) : row_at(area, run_start);
            put(area, pixels, draw, context, run_start, row_stretch_first_row(lowest, area->logical_rows, area->physical_rows),
                index - run_start);
            calls++;
        }
        for (int copy = 0; copy < copies; copy++) {   /* a row that lands twice */
            put(area, pixels, draw, context, index,
                row_stretch_first_row(row_at(area, index), area->logical_rows, area->physical_rows) + copy, 1);
            calls++;
        }
        run_start = index + 1;
    }
    return calls;
}
