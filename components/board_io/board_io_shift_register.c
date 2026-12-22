/* @req HW-231. TI SCHS211F (CD74HCT4094) 7.1: data shifts in on a rising clock, each stage reaches its output latch while the
 * strobe is high and holds while it is low; the first bit clocked in ends at QP7 after eight clocks. */
#include "board_io_shift_register.h"
#include "board_io_tokens.h"

#include <string.h>

static const char *const ROLE_NAMES[BOARD_IO_SHIFT_ROLE_COUNT] = {
    [BOARD_IO_SHIFT_LATCH_ENABLE] = "latch_enable",       [BOARD_IO_SHIFT_SUPPLY_DISABLE] = "supply_disable",
    [BOARD_IO_SHIFT_POSITIVE_SUPPLY] = "positive_supply", [BOARD_IO_SHIFT_NEGATIVE_SUPPLY] = "negative_supply",
    [BOARD_IO_SHIFT_GATE_START] = "gate_start",           [BOARD_IO_SHIFT_SCAN_DIRECTION] = "scan_direction",
    [BOARD_IO_SHIFT_MODE] = "mode",                       [BOARD_IO_SHIFT_OUTPUT_ENABLE] = "output_enable",
};

const char *board_io_shift_role_name(board_io_shift_role_t role)
{
    return ROLE_NAMES[role];
}

static int role_named(const char *name)
{
    for (int role = 0; role < BOARD_IO_SHIFT_ROLE_COUNT; role++) {
        if (!strcmp(ROLE_NAMES[role], name)) {
            return role;
        }
    }
    return -1;
}

int board_io_shift_roles_parse(const char *text, int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT])
{
    memset(output_of, -1, BOARD_IO_SHIFT_ROLE_COUNT);
    if (!text || !*text || strlen(text) >= BOARD_IO_SHIFT_TEXT) {
        return -1;
    }
    int output = 0, named = 0;
    for (const char *at = text; *at; output++, at += *at == ',') {
        char item[24];
        if (output == BOARD_IO_SHIFT_OUTPUTS || !(at = board_io_item_cut(at, item, sizeof item))) {
            return -1;
        }
        if (!strcmp(item, "-")) {
            continue;
        }
        int role = role_named(item);
        if (role < 0 || output_of[role] >= 0) {
            return -1;
        }
        output_of[role] = (int8_t) output;
        named++;
    }
    return named;
}

void board_io_shift_start(board_io_shift_register_t *chip, board_io_shift_wire_t wire,
                          const int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT])
{
    chip->wire = wire;
    memcpy(chip->output_of, output_of, BOARD_IO_SHIFT_ROLE_COUNT);
    chip->levels = 0;
}

bool board_io_shift_set(board_io_shift_register_t *chip, board_io_shift_role_t role, bool high)
{
    int output = chip->output_of[role];
    if (output < 0) {
        return false;
    }
    chip->levels = high ? (uint8_t) (chip->levels | 1u << output) : (uint8_t) (chip->levels & ~(1u << output));
    return true;
}

void board_io_shift_latch(board_io_shift_register_t *chip)
{
    board_io_shift_wire_t wire = chip->wire;
    wire.drive(wire.context, BOARD_IO_SHIFT_STROBE, false);
    for (int output = BOARD_IO_SHIFT_OUTPUTS - 1; output >= 0; output--) {
        wire.drive(wire.context, BOARD_IO_SHIFT_CLOCK, false);
        wire.drive(wire.context, BOARD_IO_SHIFT_DATA, chip->levels >> output & 1);
        wire.drive(wire.context, BOARD_IO_SHIFT_CLOCK, true);
    }
    /* Left high, as a strobe that is also a boot strap (GPIO0 on the boards we know) must be at reset. */
    wire.drive(wire.context, BOARD_IO_SHIFT_STROBE, true);
}
