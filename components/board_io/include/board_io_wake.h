/* @req HW-173 @req PWR-9. The setup line's `wake=`: up to eight id.class.pin.level.pull.modes.action tokens in 96 bytes, judged whole.
 * IDF-free, so plain cc tests it; panel/main/wake_line.c turns the indexes into the registry's enums. */
#pragma once

#include <stdint.h>

#define BOARD_IO_WAKE_MAX 8
#define BOARD_IO_WAKE_TEXT 96      /* bytes, without the terminator */
#define BOARD_IO_WAKE_NAME 9       /* an id of 1-8 characters and its terminator */
#define BOARD_IO_WAKE_PIN_MAX 63

/* Letters in the order of the strings in tools/boardgen.py WAKE_LETTERS: class "gtsnxmripvuc", level "lhe", pull "nudx", modes "aoldhp"
 * (one bit each, in that order), action "cdshpki". */
typedef struct {
    char     name[BOARD_IO_WAKE_NAME];
    uint8_t  class_index, level_index, pull_index, action_index;
    uint16_t mode_mask;
    int      pin;                  /* -1 for `-` */
} board_io_wake_t;

/* The number of sources (0 for ""), or -1 for any token that is not whole, an id or a pin twice, or more than BOARD_IO_WAKE_MAX. */
int board_io_wake_parse(const char *text, board_io_wake_t rows[BOARD_IO_WAKE_MAX]);
