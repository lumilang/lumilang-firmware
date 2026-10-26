/* @req HW-83 @req HW-67 @req HW-183. A board's power enables, expander holds and battery readings as the setup line
 * carries them; IDF-free so plain cc tests it. */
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

/* @req HW-186. A pin a board file marks `charge: true` in `expander_hold:`: the only kind `chg=` may hold on that board.
 * A table of them ends at a NULL board. */
typedef struct {
    const char *board;
    int         address, pin;
} board_io_charge_pin_t;

/* `chg=`: board_io_expander_holds_parse()'s form, each hold one of `board`'s rows in `allowed`, so a charge line cannot
 * reach a supply. How many, 0 for "", or -1 for anything else (holds then undefined). */
int board_io_charge_holds_parse(const char *text, const char *board, const board_io_charge_pin_t *allowed,
                                board_io_expander_hold_t *holds);

/* The plain holds then the charge holds into `merged` (BOARD_IO_HOLD_MAX * 2); a pin in both is kept once, at the charge
 * hold's level: the later write wins. How many; neither count is negative. */
int board_io_holds_merge(const board_io_expander_hold_t *plain, int plain_count, const board_io_expander_hold_t *charge,
                         int charge_count, board_io_expander_hold_t *merged);

/* @req HW-183. How a board reads one battery fact: not at all, a GPIO at a level, or the power monitor's current. */
typedef enum { BOARD_IO_SENSE_NONE, BOARD_IO_SENSE_PIN, BOARD_IO_SENSE_CURRENT_SIGN } board_io_sense_form_t;

typedef struct {
    board_io_sense_form_t form;
    int                   pin, level;   /* BOARD_IO_SENSE_PIN only */
} board_io_sense_t;

#define BOARD_IO_SENSE_FACTS 3   /* charging, external power, a fitted cell: bsense='s order */
#define BOARD_IO_SENSE_TEXT 39   /* "current_sign,current_sign,current_sign" and its terminator */

/* bsense=: 1-3 items in fact order, each `G:L` (a GPIO 0-48 read at level 0 or 1), `current_sign` (the power monitor's
 * current at zero or above) or `-`, not all `-`. Every fact into facts (NONE past the last item); how many items, 0 for
 * "", or -1 for anything else. */
int board_io_sense_parse(const char *text, board_io_sense_t facts[BOARD_IO_SENSE_FACTS]);
