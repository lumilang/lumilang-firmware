/* @req HW-231. A serial-in, parallel-out latch (74HC4094, 74HCT4094) whose eight outputs carry a board's panel control and supply
 * lines, clocked out on three GPIOs. The engine is IDF-free, so plain cc tests every edge it makes. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BOARD_IO_SHIFT_OUTPUTS 8
#define BOARD_IO_SHIFT_TEXT 160   /* eight role names, seven commas and a terminator */

/* What an output carries, by the panel line's name; the level is the line's own, so an active-low line is set low to act. */
typedef enum {
    BOARD_IO_SHIFT_LATCH_ENABLE,     /* the source driver's LE */
    BOARD_IO_SHIFT_SUPPLY_DISABLE,   /* turns the panel supplies' regulator off */
    BOARD_IO_SHIFT_POSITIVE_SUPPLY,  /* the positive panel rail's enable */
    BOARD_IO_SHIFT_NEGATIVE_SUPPLY,  /* the negative panel rail's enable */
    BOARD_IO_SHIFT_GATE_START,       /* the gate driver's start pulse (STV, SPV) */
    BOARD_IO_SHIFT_SCAN_DIRECTION,
    BOARD_IO_SHIFT_MODE,             /* the gate driver's MODE */
    BOARD_IO_SHIFT_OUTPUT_ENABLE,    /* the source driver's OE */
    BOARD_IO_SHIFT_ROLE_COUNT
} board_io_shift_role_t;

typedef enum { BOARD_IO_SHIFT_DATA, BOARD_IO_SHIFT_CLOCK, BOARD_IO_SHIFT_STROBE, BOARD_IO_SHIFT_LINE_COUNT } board_io_shift_line_t;

/* Drives one of the three lines; the engine never reads anything back, the chip having no output to read. */
typedef struct {
    void *context;
    void (*drive)(void *context, board_io_shift_line_t line, bool high);
} board_io_shift_wire_t;

typedef struct {
    board_io_shift_wire_t wire;
    int8_t                output_of[BOARD_IO_SHIFT_ROLE_COUNT];   /* QP0-QP7 carrying each role, -1 for a role no output carries */
    uint8_t               levels;                                 /* QP0 in bit 0, as the next latch will show them */
} board_io_shift_register_t;

/* The board data's form: one role name or `-` per output, QP0 first, comma apart, at most eight, no role twice ("latch_enable,
 * supply_disable,positive_supply,negative_supply,gate_start,scan_direction,mode,output_enable"). The roles named, or -1 for
 * anything else (output_of then undefined). */
int board_io_shift_roles_parse(const char *text, int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT]);
/* The name `role` takes in that form. */
const char *board_io_shift_role_name(board_io_shift_role_t role);

/* Every output low in the shadow; nothing is driven until the first latch. */
void board_io_shift_start(board_io_shift_register_t *chip, board_io_shift_wire_t wire,
                          const int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT]);
/* The role's level in the shadow, shown at the next latch; false for a role no output carries. */
bool board_io_shift_set(board_io_shift_register_t *chip, board_io_shift_role_t role, bool high);
/* The shadow clocked in QP7 first with the strobe low, so the outputs hold until all eight change at once when it rises. */
void board_io_shift_latch(board_io_shift_register_t *chip);
