/* @req HW-231. The latch engine against a model of the 74HCT4094 (TI SCHS211F 7.1): the outputs it shows after each latch, and that
 * they never pass through a value nobody asked for. cc -Wall -Wextra -Werror -o t test_board_io_shift_register.c ../board_io_shift_register.c -I../include */
#include <stdio.h>
#include <string.h>

#include "board_io_shift_register.h"

/* Stages and outputs QP0 in bit 0: a rising clock moves each stage up one and takes the data line into QP0's stage; the outputs
 * follow the stages while the strobe is high and hold while it is low. */
typedef struct {
    bool    lines[BOARD_IO_SHIFT_LINE_COUNT];
    uint8_t stages, outputs;
    int     output_changes, clocks_while_open;
} model_t;

static void model_drive(void *context, board_io_shift_line_t line, bool high)
{
    model_t *chip = context;
    bool rising = high && !chip->lines[line];
    chip->lines[line] = high;
    if (line == BOARD_IO_SHIFT_CLOCK && rising) {
        chip->stages = (uint8_t) (chip->stages << 1 | chip->lines[BOARD_IO_SHIFT_DATA]);
        chip->clocks_while_open += chip->lines[BOARD_IO_SHIFT_STROBE];
    }
    if (chip->lines[BOARD_IO_SHIFT_STROBE] && chip->outputs != chip->stages) {
        chip->outputs = chip->stages;
        chip->output_changes++;
    }
}

static int failures;

static void expect(bool ok, const char *what)
{
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* The LILYGO T5 4.7 inch S3 (H578): its push order OE, MODE, scan direction, STV, -V, +V, power disable, LE puts LE on QP0. */
static const char VENDOR_PUSH_ORDER[] = "latch_enable,supply_disable,positive_supply,negative_supply,gate_start,scan_direction,mode,output_enable";

static void check_parse(void)
{
    int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT];
    expect(board_io_shift_roles_parse(VENDOR_PUSH_ORDER, output_of) == 8, "the eight roles parse");
    for (int role = 0; role < BOARD_IO_SHIFT_ROLE_COUNT; role++) {
        expect(output_of[role] == role, "each role sits on the output the T5 4.7's push order gives it");
    }
    expect(board_io_shift_roles_parse("-,-,gate_start", output_of) == 1 && output_of[BOARD_IO_SHIFT_GATE_START] == 2
               && output_of[BOARD_IO_SHIFT_LATCH_ENABLE] == -1, "a dash leaves its output to no role");
    static const char *const REFUSED[] = {
        "", "mode,mode", "mode,,gate_start", "mode,", ",mode", "strobe", "Mode",
        "-,-,-,-,-,-,-,-,mode",
        "latch_enable,supply_disable,positive_supply,negative_supply,gate_start,scan_direction,mode,output_enable,-",
    };
    for (size_t entry = 0; entry < sizeof REFUSED / sizeof REFUSED[0]; entry++) {
        expect(board_io_shift_roles_parse(REFUSED[entry], output_of) == -1, REFUSED[entry]);
    }
    expect(board_io_shift_roles_parse(NULL, output_of) == -1, "no text is refused");
    for (int role = 0; role < BOARD_IO_SHIFT_ROLE_COUNT; role++) {
        int8_t named[BOARD_IO_SHIFT_ROLE_COUNT];
        expect(board_io_shift_roles_parse(board_io_shift_role_name((board_io_shift_role_t) role), named) == 1 && named[role] == 0,
               "each role's name parses back to it");
    }
}

static void check_latch(void)
{
    int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT];
    board_io_shift_roles_parse(VENDOR_PUSH_ORDER, output_of);
    model_t model = {.stages = 0xA5, .outputs = 0xA5, .lines = {[BOARD_IO_SHIFT_STROBE] = true}};   /* a power-up's leftovers */
    board_io_shift_register_t chip;
    board_io_shift_start(&chip, (board_io_shift_wire_t) {.context = &model, .drive = model_drive}, output_of);
    /* The vendor's first state: supply off, STV and scan direction high, the rest low; its bit-field byte is 0x32. */
    board_io_shift_set(&chip, BOARD_IO_SHIFT_SUPPLY_DISABLE, true);
    board_io_shift_set(&chip, BOARD_IO_SHIFT_GATE_START, true);
    board_io_shift_set(&chip, BOARD_IO_SHIFT_SCAN_DIRECTION, true);
    expect(model.output_changes == 0, "setting a role drives nothing before the latch");
    board_io_shift_latch(&chip);
    expect(model.outputs == 0x32, "the first latch shows the vendor's first state, 0x32");
    expect(model.output_changes == 1, "the outputs change once, from the leftovers to the state asked for");
    expect(model.clocks_while_open == 0, "no clock rises while the strobe is high");
    expect(model.lines[BOARD_IO_SHIFT_STROBE], "the strobe ends high");
    /* The power-up order on the vendor's sequence: supply on, then -V, then +V; each latch moves exactly one output. */
    static const struct {
        board_io_shift_role_t role;
        bool                  high;
        uint8_t               outputs;
    } STEPS[] = {
        {BOARD_IO_SHIFT_SUPPLY_DISABLE, false, 0x30}, {BOARD_IO_SHIFT_NEGATIVE_SUPPLY, true, 0x38},
        {BOARD_IO_SHIFT_POSITIVE_SUPPLY, true, 0x3C}, {BOARD_IO_SHIFT_OUTPUT_ENABLE, true, 0xBC},
        {BOARD_IO_SHIFT_LATCH_ENABLE, true, 0xBD},    {BOARD_IO_SHIFT_LATCH_ENABLE, false, 0xBC},
        {BOARD_IO_SHIFT_MODE, true, 0xFC},
    };
    for (size_t step = 0; step < sizeof STEPS / sizeof STEPS[0]; step++) {
        int before = model.output_changes;
        board_io_shift_set(&chip, STEPS[step].role, STEPS[step].high);
        board_io_shift_latch(&chip);
        char what[80];
        snprintf(what, sizeof what, "step %zu: %s %d shows 0x%02X, read 0x%02X", step, board_io_shift_role_name(STEPS[step].role),
                 STEPS[step].high, STEPS[step].outputs, model.outputs);
        expect(model.outputs == STEPS[step].outputs && model.output_changes == before + 1, what);
    }
    int before = model.output_changes;
    board_io_shift_latch(&chip);
    expect(model.output_changes == before && model.clocks_while_open == 0, "a latch with nothing changed moves no output");
    int8_t other[BOARD_IO_SHIFT_ROLE_COUNT];
    board_io_shift_roles_parse("mode,-,gate_start", other);
    board_io_shift_start(&chip, chip.wire, other);
    board_io_shift_set(&chip, BOARD_IO_SHIFT_MODE, true);
    board_io_shift_set(&chip, BOARD_IO_SHIFT_GATE_START, true);
    board_io_shift_latch(&chip);
    expect(model.outputs == 0x05, "another board's order puts MODE on QP0 and the gate start on QP2");
    expect(!board_io_shift_set(&chip, BOARD_IO_SHIFT_OUTPUT_ENABLE, true) && chip.levels == 0x05,
           "a role on no output is refused and sets nothing");
}

int main(void)
{
    check_parse();
    check_latch();
    printf("shift register: %d failure(s)\n", failures);
    return failures != 0;
}
