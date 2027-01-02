/* @req HW-285. Register facts (X-Powers AXP2101; the references are in requirements/HW-285.md): 0x03 reads 0x4A; 0x90 bit0
 * ALDO1 .. bit3 ALDO4, bit7 DLDO1; voltages ALDO1..4 0x92..0x95, DLDO1 0x99, value (millivolts - 500) / 100. */
#include "board_io_pmic.h"

#include <stddef.h>

enum { ID_REGISTER = 0x03, ID_AXP2101 = 0x4A, ENABLE_REGISTER = 0x90, ALDO2_REGISTER = 0x93, DLDO1_REGISTER = 0x99 };
enum { ALDO2_BIT = 1, DLDO1_BIT = 7 };
enum { MOST_CODE = 0x1C };   /* 3.3 V: no board's maker states more for either rail */
enum { CORES3_BACKLIGHT_CODE = 0x18 /* 2.9 V */, AMOLED206_PANEL_CODE = 0x1C /* 3.3 V */ };
_Static_assert((int) CORES3_BACKLIGHT_CODE <= (int) MOST_CODE && (int) AMOLED206_PANEL_CODE <= (int) MOST_CODE, "no rail above 3.3 V");

/* M5Stack CoreS3 expander: 0x10 reads 0x23; a 1 in 0x04 (P0) or 0x05 (P1) makes a pin an input. It powers on driving all 16. */
enum { AW9523_ID_REGISTER = 0x10, AW9523_ID = 0x23, AW9523_P0_DIRECTION = 0x04, AW9523_P1_DIRECTION = 0x05 };
/* P0_3 ES_INT, P0_4; P1_2 TOUCH_INT, P1_3 AW_INT: other chips drive them. */
enum { CORES3_P0_INPUTS = 0x18, CORES3_P1_INPUTS = 0x0C };

static const struct {
    board_io_part_chip_t board;
    uint8_t              voltage_register, code, bit;
    bool                 light;
} RAILS[] = {
    /* M5Stack CoreS3: DLDO1 is the backlight (net VCC_BL); the panel's logic is the MCU's 3V3. */
    {BOARD_IO_PART_AXP2101_CORES3, DLDO1_REGISTER, CORES3_BACKLIGHT_CODE, DLDO1_BIT, true},
    /* Waveshare ESP32-S3-Touch-AMOLED-2.06: ALDO2 pulls DSI_PWR_EN; the light is the panel's own command. */
    {BOARD_IO_PART_AXP2101_AMOLED206, ALDO2_REGISTER, AMOLED206_PANEL_CODE, ALDO2_BIT, false},
};

static int rail_of(board_io_part_chip_t board)
{
    for (size_t rail = 0; rail < sizeof RAILS / sizeof RAILS[0]; rail++) {
        if (RAILS[rail].board == board) {
            return (int) rail;
        }
    }
    return -1;
}

/* One bit of the enable register; a failed read is never taken as 0, which would switch every other rail off. */
static bool enable(const board_io_pmic_wire_t *wire, int bit, bool on)
{
    uint8_t value;
    if (!wire->read(wire->context, ENABLE_REGISTER, &value)) {
        return false;
    }
    uint8_t next = (uint8_t) (on ? value | (1u << bit) : value & ~(1u << bit));
    return next == value || wire->write(wire->context, ENABLE_REGISTER, next);
}

bool board_io_pmic_prepare(const board_io_pmic_wire_t *wire, board_io_part_chip_t board)
{
    int rail = rail_of(board);
    uint8_t id;
    if (rail < 0 || !wire->read(wire->context, ID_REGISTER, &id) || id != ID_AXP2101) {
        return false;
    }
    return wire->write(wire->context, RAILS[rail].voltage_register, RAILS[rail].code)
           && enable(wire, RAILS[rail].bit, !RAILS[rail].light);
}

bool board_io_pmic_light(const board_io_pmic_wire_t *wire, board_io_part_chip_t board, bool on)
{
    int rail = rail_of(board);
    return rail >= 0 && RAILS[rail].light && enable(wire, RAILS[rail].bit, on);
}

static bool set_bits(const board_io_pmic_wire_t *wire, uint8_t register_address, uint8_t mask)
{
    uint8_t value;
    return wire->read(wire->context, register_address, &value) && wire->write(wire->context, register_address, (uint8_t) (value | mask));
}

bool board_io_pmic_cores3_inputs(const board_io_pmic_wire_t *expander)
{
    uint8_t id;
    if (!expander->read(expander->context, AW9523_ID_REGISTER, &id) || id != AW9523_ID) {
        return false;
    }
    return set_bits(expander, AW9523_P0_DIRECTION, CORES3_P0_INPUTS) && set_bits(expander, AW9523_P1_DIRECTION, CORES3_P1_INPUTS);
}
