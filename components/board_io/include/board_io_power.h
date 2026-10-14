/* @req HW-83. A board's power enables as the setup line carries them; IDF-free so plain cc tests it. */
#pragma once

#include <stddef.h>

#define BOARD_IO_POWER_MAX 4
#define BOARD_IO_POWER_TEXT 20   /* "48:1,47:0,46:1,45:0" and its terminator */

/* `G:L[,G:L...]`: up to BOARD_IO_POWER_MAX pairs, G 0-48 without a leading zero, L 0 or 1, no GPIO twice.
 * The pairs into pins/levels; how many, 0 for "", or -1 for anything else (pins/levels then undefined). */
int board_io_power_parse(const char *text, int *pins, int *levels);
