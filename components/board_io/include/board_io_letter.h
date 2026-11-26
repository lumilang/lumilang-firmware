/* @req HW-163. The letter F both the probe (`draw letter`) and the panel's display test (UI-118) draw. Portable C: no ESP-IDF. */
#pragma once

#include <stdbool.h>

/* Three rectangles of an 8 by 10 unit box, so no turn or mirror of it looks like another. */
#define BOARD_IO_LETTER_RECTS 3
typedef struct { int x, y, width, height; } board_io_letter_rect_t;

/* The rectangles (stem, top arm, middle arm) centred on a width by height screen; the unit is a thirteenth of the short side. */
void board_io_letter_rects(int width, int height, board_io_letter_rect_t out[BOARD_IO_LETTER_RECTS]);
/* Whether the F covers pixel (x, y): what a one-bit screen draws. */
bool board_io_letter_covers(int width, int height, int x, int y);
