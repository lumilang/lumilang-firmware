/* @req HW-83 @req HW-67. A board's power enables and expander holds as the setup line carries them; IDF-free so
 * plain cc tests it. */
#pragma once

#include <stddef.h>

#define BOARD_IO_POWER_MAX 4
#define BOARD_IO_POWER_TEXT 20   /* "48:1,47:0,46:1,45:0" and its terminator */

/* `G:L[,G:L...]`: up to BOARD_IO_POWER_MAX pairs, G 0-48 without a leading zero, L 0 or 1, no GPIO twice.
 * The pairs into pins/levels; how many, 0 for "", or -1 for anything else (pins/levels then undefined). */
int board_io_power_parse(const char *text, int *pins, int *levels);

/* @req HW-67. An expander output a board holds from display start: the Tab5's C6 supply, 0x44 P0 high. */
typedef struct {
    int address, pin, level;
} board_io_expander_hold_t;

#define BOARD_IO_HOLD_MAX 4
#define BOARD_IO_HOLD_TEXT 40   /* "0x44:15:1," four times and its terminator */

/* `0xAA:P:L[,...]`: up to BOARD_IO_HOLD_MAX holds, AA two hex digits 08-77, P 0-15 without a leading zero, L 0 or 1,
 * no address and pin twice. How many, 0 for "", or -1 for anything else (holds then undefined). */
int board_io_expander_holds_parse(const char *text, board_io_expander_hold_t *holds);
