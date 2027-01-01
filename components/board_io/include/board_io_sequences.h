/* @req HW-165. Controllers with an init of their own, taken from a named source and not yet seen on a screen. Portable C: the host test reads these tables. */
#pragma once

#include "board_io.h"
#include "dcs_panel.h"

typedef struct {
    board_io_panel_kind_t kind;
    dcs_table_t           table;
} board_io_sequence_t;

/* `kind`'s sequence, or NULL when it has none (it uses its esp_lcd driver's own init, or the ILI9341 init it borrows). */
const dcs_table_t *board_io_sequence(board_io_panel_kind_t kind);
