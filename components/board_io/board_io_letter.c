/* @req HW-163. The letter F's rectangles, one table for the probe and the panel. Portable C: plain cc tests it. */
#include "board_io_letter.h"

void board_io_letter_rects(int width, int height, board_io_letter_rect_t out[BOARD_IO_LETTER_RECTS])
{
    /* Stem, top arm, middle arm, in units from the box's top left; the box is 8 wide and 10 tall. */
    static const int UNITS[BOARD_IO_LETTER_RECTS][4] = {{0, 0, 2, 10}, {2, 0, 6, 2}, {2, 4, 4, 2}};
    int unit = (width < height ? width : height) / 13;   /* the box half-diagonal is 6.4 units, inside a round glass of the short side */
    int left = (width - 8 * unit) / 2, top = (height - 10 * unit) / 2;
    for (int index = 0; index < BOARD_IO_LETTER_RECTS; index++) {
        out[index] = (board_io_letter_rect_t) {left + UNITS[index][0] * unit, top + UNITS[index][1] * unit, UNITS[index][2] * unit, UNITS[index][3] * unit};
    }
}

bool board_io_letter_covers(int width, int height, int x, int y)
{
    board_io_letter_rect_t rects[BOARD_IO_LETTER_RECTS];
    board_io_letter_rects(width, height, rects);
    for (int index = 0; index < BOARD_IO_LETTER_RECTS; index++) {
        if (x >= rects[index].x && x < rects[index].x + rects[index].width && y >= rects[index].y && y < rects[index].y + rects[index].height) {
            return true;
        }
    }
    return false;
}
