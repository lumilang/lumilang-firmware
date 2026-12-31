/* @req HW-285. Every transfer of board_io_pmic.c against a fake register file.
 * cc -Wall -Wextra -Werror -o test_board_io_pmic test_board_io_pmic.c ../board_io_pmic.c ../board_io_part.c -I../include */
#include "board_io_pmic.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(bool held, const char *what)
{
    if (held) return;
    failures++;
    printf("FAIL %s\n", what);
}

typedef struct {
    uint8_t registers[256];
    int     writes, written[8], refuse_read;   /* refuse_read: -1 none */
} chip_t;

static bool read_register(void *context, uint8_t address, uint8_t *value)
{
    chip_t *chip = context;
    *value = chip->registers[address];
    return address != chip->refuse_read;
}

static bool write_register(void *context, uint8_t address, uint8_t value)
{
    chip_t *chip = context;
    if (chip->writes < 8) chip->written[chip->writes] = address;
    chip->writes++;
    chip->registers[address] = value;
    return true;
}

static chip_t fresh(uint8_t id, uint8_t enabled)
{
    chip_t chip = {.refuse_read = -1};
    chip.registers[0x03] = id;
    chip.registers[0x90] = enabled;
    return chip;
}

/* Each rail's write order, value and bit. */
static void rails_are_set(void)
{
    chip_t chip = fresh(0x4A, 0x0D);
    board_io_pmic_wire_t wire = {&chip, read_register, write_register};

    check(board_io_pmic_prepare(&wire, BOARD_IO_PART_AXP2101_AMOLED206), "the 2.06's rail is set");
    check(chip.writes == 2 && chip.written[0] == 0x93 && chip.written[1] == 0x90, "voltage first, then enable, nothing else");
    check(chip.registers[0x93] == 0x1C && chip.registers[0x90] == 0x0F, "ALDO2 at 3.3 V, the other rails as found");
    check(!board_io_pmic_light(&wire, BOARD_IO_PART_AXP2101_AMOLED206, false) && chip.writes == 2, "the AMOLED's light is no rail");

    chip = fresh(0x4A, 0x9D);
    check(board_io_pmic_prepare(&wire, BOARD_IO_PART_AXP2101_CORES3), "the CoreS3's rail is set");
    check(chip.registers[0x99] == 0x18 && chip.registers[0x90] == 0x1D, "DLDO1 at 2.9 V and off until the light is asked for");
    check(board_io_pmic_light(&wire, BOARD_IO_PART_AXP2101_CORES3, true) && chip.registers[0x90] == 0x9D, "light on: bit 7 alone");
    check(board_io_pmic_light(&wire, BOARD_IO_PART_AXP2101_CORES3, false) && chip.registers[0x90] == 0x1D, "light off: bit 7 alone");
    check(chip.written[0] == 0x99, "the voltage is written before the rail ever comes on");

}

static void refusals_write_nothing(void)
{
    chip_t chip = fresh(0x4A, 0x00);
    board_io_pmic_wire_t wire = {&chip, read_register, write_register};
    chip = fresh(0x03, 0x00);   /* an AXP192 answers 0x03 */
    check(!board_io_pmic_prepare(&wire, BOARD_IO_PART_AXP2101_CORES3) && chip.writes == 0, "another chip is not written");
    chip = fresh(0x4A, 0x00);
    chip.refuse_read = 0x03;
    check(!board_io_pmic_prepare(&wire, BOARD_IO_PART_AXP2101_AMOLED206) && chip.writes == 0, "an unread id writes nothing");
    chip = fresh(0x4A, 0x0D);
    chip.refuse_read = 0x90;
    check(!board_io_pmic_prepare(&wire, BOARD_IO_PART_AXP2101_AMOLED206) && chip.registers[0x90] == 0x0D, "an unread enable register is not written");
    chip = fresh(0x4A, 0x00);
    check(!board_io_pmic_prepare(&wire, BOARD_IO_PART_AXP2101) && chip.writes == 0, "a part that names no board's rail writes nothing");

}

static void expander_lines_become_inputs(void)
{
    chip_t chip = fresh(0x00, 0x00);
    board_io_pmic_wire_t wire = {&chip, read_register, write_register};
    chip.registers[0x10] = 0x23;
    chip.registers[0x05] = 0x40;
    check(board_io_pmic_cores3_inputs(&wire) && chip.registers[0x04] == 0x18 && chip.registers[0x05] == 0x4C, "the interrupt lines are inputs, the rest as found");
    check(chip.writes == 2, "two direction registers and nothing else");
    chip = fresh(0x00, 0x00);
    check(!board_io_pmic_cores3_inputs(&wire) && chip.writes == 0, "another expander is not written");

}

static void the_line_names_a_rail(void)
{
    board_io_part_t parts[BOARD_IO_PART_MAX];
    check(board_io_part_parse("cores3bl:touch:0x34:-", parts) == 1 && parts[0].chip == BOARD_IO_PART_AXP2101_CORES3, "the line names the CoreS3");
    check(board_io_part_parse("ws206pwr:touch:0x34:-", parts) == 1 && parts[0].chip == BOARD_IO_PART_AXP2101_AMOLED206, "the line names the 2.06");
    check(board_io_part_parse("cores3bl:touch:0x34:-,ws206pwr:12.11:0x34:-", parts) == -1, "one board's rail a line");

}

int main(void)
{
    rails_are_set();
    refusals_write_nothing();
    expander_lines_become_inputs();
    the_line_names_a_rail();
    printf("test_board_io_pmic: %d failures\n", failures);
    return failures ? 1 : 0;
}
