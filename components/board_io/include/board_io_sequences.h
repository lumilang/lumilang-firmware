/* @req HW-165. Controllers with an init of their own, taken from a named source and not yet seen on a screen. Portable C: the host test reads these tables. */
#pragma once

#include "board_io.h"

typedef struct {
    board_io_panel_kind_t          kind;
    const board_io_lcd_command_t  *commands;
    int                            count;
    const char                    *source;   /* repository, commit, file and lines of the table it was transcribed from */
} board_io_sequence_t;

/* `kind`'s sequence, or NULL when it has none (it uses its esp_lcd driver's own init, or the ILI9341 init it borrows). */
const board_io_sequence_t *board_io_sequence(board_io_panel_kind_t kind);
