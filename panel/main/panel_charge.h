/* @req HW-186. A stored chg= read against the board file's marked charger switches. */
#pragma once

#include "board_hold.h"
#include "board_io_power.h"
#include "panel.h"

/* The holds of `config`'s chg= into `holds` (BOARD_IO_HOLD_MAX): how many, or -1 when a pin is not one its board file marks `charge: true`. */
static inline int panel_config_charge_holds(const panel_config_t *config, board_io_expander_hold_t *holds)
{
    return board_io_charge_holds_parse(config->charge_holds, config->id, BOARD_CHARGE_PINS, holds);
}
