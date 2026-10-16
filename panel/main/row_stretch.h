/* @req HW-95. Pixels taller than they are wide: LVGL draws square pixels on fewer rows and the flush writes some of
 * them twice. Pure and IDF-free, so panel/test/test_row_stretch.c builds it with plain cc. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* `pxa` from which a row is stretched: below it the doubled rows cost more than the 3 % they correct. */
#define ROW_STRETCH_MIN_ASPECT 1030

/* The rows LVGL draws on `physical_rows` of glass at `pixel_aspect`; `physical_rows` where nothing stretches. */
int row_stretch_logical_rows(int physical_rows, int pixel_aspect);

/* The first glass row of logical row `logical_row`; `physical_rows` for the row past the last. Each row spans one or two. */
int row_stretch_first_row(int logical_row, int logical_rows, int physical_rows);

/* The logical row drawn on glass row `physical_row`, which is also where a touch there lands. */
int row_stretch_logical_row(int physical_row, int logical_rows, int physical_rows);

typedef struct {
    int logical_rows, physical_rows;
    int column_start, column_end;       /* the columns of the area on the glass, end exclusive */
    int first_row, row_count;           /* the logical rows of the area */
    bool reversed;                      /* the pixels hold the last row first and land from the glass's far end (180) */
    bool turned_by_copy;                /* the pixels are in order and the copy turns each rectangle 180, so it lands from the far end */
    size_t row_bytes;
} row_stretch_area_t;

/* Receives a rectangle of the glass (ends exclusive) and its pixels. */
typedef void (*row_stretch_draw_t)(void *context, int x_start, int y_start, int x_end, int y_end, const uint8_t *pixels);

/* Hands the area to `draw` in the fewest calls: rows that land once go together, a row that lands twice goes twice.
 * Returns the calls; `draw` NULL only counts them. */
int row_stretch_emit(const row_stretch_area_t *area, const uint8_t *pixels, row_stretch_draw_t draw, void *context);
