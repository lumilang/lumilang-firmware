/* @req HW-161 */
#include "board_io_expander_map.h"

#include <string.h>

/* Awinic AW9523B V1.1.1 tables 1, 4-10: power-on drives all 16 pins from the AD strap levels, so read and never reset (0x7F); a 1 on port 0 floats until GPOMD (0x11 bit 4) is set. */
static const board_io_expander_map_t MAPS[] = {
    {.kind = BOARD_IO_EXPANDER_AW9523, .pins = 16, .output_register = BOARD_IO_AW9523_OUTPUT_REGISTER,
     .direction_register = BOARD_IO_AW9523_DIRECTION_REGISTER,
     .one_is_output = false, .identity_register = 0x10, .identity_value = 0x23, .push_pull_register = 0x11,
     .push_pull_mask = 0x10},
#if BOARD_IO_MCP23017_LINKED
    /* MCP23017 (DS20001952D table 3-3): no identity register, no push-pull switch; IODIR 0xFF at power-on, so every pin an input. */
    {.kind = BOARD_IO_EXPANDER_MCP23017, .pins = 16, .output_register = BOARD_IO_MCP23017_OUTPUT_REGISTER,
     .direction_register = BOARD_IO_MCP23017_DIRECTION_REGISTER, .one_is_output = false, .identity_register = -1,
     .push_pull_register = -1},
#endif
#if BOARD_IO_M5_EXPANDERS
    /* Whole ports, so the engine reads both of the M5IOE1's and the M5PM1's one; board_io_m5_set() refuses the reserved bits. */
    {.kind = BOARD_IO_EXPANDER_M5IOE1, .pins = 16, .output_register = BOARD_IO_M5IOE1_OUTPUT_REGISTER,
     .direction_register = BOARD_IO_M5IOE1_DIRECTION_REGISTER, .one_is_output = true, .identity_register = -1, .push_pull_register = -1},
    {.kind = BOARD_IO_EXPANDER_M5PM1, .pins = 8, .output_register = BOARD_IO_M5PM1_OUTPUT_REGISTER,
     .direction_register = BOARD_IO_M5PM1_DIRECTION_REGISTER, .one_is_output = true,
     .identity_register = BOARD_IO_M5PM1_IDENTITY_REGISTER, .identity_value = BOARD_IO_M5PM1_IDENTITY, .push_pull_register = -1},
#endif
};

uint8_t board_io_ch422g_address(int index)
{
    static const uint8_t ADDRESSES[BOARD_IO_CH422G_ADDRESS_COUNT] = {0x23, BOARD_IO_CH422G_SYSTEM_ADDRESS,
                                                                    BOARD_IO_CH422G_INPUT_ADDRESS, BOARD_IO_CH422G_OUTPUT_ADDRESS};
    return ADDRESSES[index];
}

/* The PCA9554 and TCA9555 numbers are NXP's register maps; the probe's expander step switches a pin by these after reading them back. */
static const board_io_expander_layout_t LAYOUTS[] = {
    {"PCA9554", BOARD_IO_EXPANDER_TCA9554, 8, 0x00, 0x01, 0x03, false, -1, 1, -1, -1},
    {"TCA9555", BOARD_IO_EXPANDER_XL9535, 16, 0x00, 0x02, 0x06, false, -1, 1, -1, -1},
    {"AW9523", BOARD_IO_EXPANDER_AW9523, 16, BOARD_IO_AW9523_INPUT_REGISTER, BOARD_IO_AW9523_OUTPUT_REGISTER,
     BOARD_IO_AW9523_DIRECTION_REGISTER, false, -1, 0, -1, -1},
    {"CH422G", BOARD_IO_EXPANDER_CH422G, 8, -1, 0, 0, false, -1, 1, -1, -1},
    {"PI4IOE5V6408", BOARD_IO_EXPANDER_PI4IOE5V6408, 8, BOARD_IO_PI4IOE_INPUT_REGISTER, BOARD_IO_PI4IOE_OUTPUT_REGISTER,
     BOARD_IO_PI4IOE_DIRECTION_REGISTER, true, BOARD_IO_PI4IOE_HIGH_Z_REGISTER, -1, BOARD_IO_PI4IOE_PULL_ENABLE_REGISTER,
     BOARD_IO_PI4IOE_PULL_SELECT_REGISTER},
#if BOARD_IO_MCP23017_LINKED
    /* GPPU is a pull-up enable only, so it is the select register too: an enabled pull is a pull-up. */
    {"MCP23017", BOARD_IO_EXPANDER_MCP23017, 16, BOARD_IO_MCP23017_INPUT_REGISTER, BOARD_IO_MCP23017_OUTPUT_REGISTER,
     BOARD_IO_MCP23017_DIRECTION_REGISTER, false, -1, -1, BOARD_IO_MCP23017_PULL_UP_REGISTER, BOARD_IO_MCP23017_PULL_UP_REGISTER},
#endif
#if BOARD_IO_M5_EXPANDERS
    /* Whole ports, as the probe reads pins / 8 bytes. DRIVE stands for high-impedance: a 1 is open-drain, so a high floats. */
    {"M5IOE1", BOARD_IO_EXPANDER_M5IOE1, 16, BOARD_IO_M5IOE1_INPUT_REGISTER, BOARD_IO_M5IOE1_OUTPUT_REGISTER,
     BOARD_IO_M5IOE1_DIRECTION_REGISTER, true, BOARD_IO_M5IOE1_DRIVE_REGISTER, 0, -1, -1},
    {"M5PM1", BOARD_IO_EXPANDER_M5PM1, 8, BOARD_IO_M5PM1_INPUT_REGISTER, BOARD_IO_M5PM1_OUTPUT_REGISTER,
     BOARD_IO_M5PM1_DIRECTION_REGISTER, true, BOARD_IO_M5PM1_DRIVE_REGISTER, 0, -1, -1},
#endif
};

const board_io_expander_layout_t *board_io_expander_layout_named(const char *name)
{
    for (size_t entry = 0; name && entry < sizeof LAYOUTS / sizeof LAYOUTS[0]; entry++) {
        if (!strcmp(LAYOUTS[entry].name, name)) {
            return &LAYOUTS[entry];
        }
    }
    return NULL;
}

const board_io_expander_layout_t *board_io_expander_layout_of(board_io_expander_kind_t kind)
{
    for (size_t entry = 0; entry < sizeof LAYOUTS / sizeof LAYOUTS[0]; entry++) {
        if (LAYOUTS[entry].kind == kind) {
            return &LAYOUTS[entry];
        }
    }
    return NULL;
}

const board_io_expander_map_t *board_io_expander_map_of(board_io_expander_kind_t kind)
{
    for (size_t entry = 0; entry < sizeof MAPS / sizeof MAPS[0]; entry++) {
        if (MAPS[entry].kind == kind) {
            return &MAPS[entry];
        }
    }
    return NULL;
}

static int register_write(board_io_mapped_expander_t *chip, uint8_t register_index, uint8_t value)
{
    const uint8_t bytes[2] = {register_index, value};
    return chip->wire.write(chip->wire.context, bytes, sizeof bytes);
}

int board_io_mapped_open(board_io_mapped_expander_t *chip, const board_io_expander_map_t *map,
                         board_io_expander_wire_t wire)
{
    *chip = (board_io_mapped_expander_t) {.map = map, .wire = wire};
    int result = 0;
    if (map->identity_register >= 0) {
        result = wire.read(wire.context, (uint8_t) map->identity_register, &chip->identity_read);
        result = result ? result : chip->identity_read == map->identity_value ? 0 : BOARD_IO_MAPPED_NOT_FOUND;
    }
    for (int port = 0; !result && port < map->pins / 8; port++) {
        result = wire.read(wire.context, (uint8_t) (map->output_register + port), &chip->output[port]);
        result = result ? result : wire.read(wire.context, (uint8_t) (map->direction_register + port), &chip->direction[port]);
    }
    return result;
}

static int push_pull_enable(board_io_mapped_expander_t *chip)
{
    uint8_t value = 0;
    int result = chip->wire.read(chip->wire.context, (uint8_t) chip->map->push_pull_register, &value);
    result = result ? result : register_write(chip, (uint8_t) chip->map->push_pull_register, value | chip->map->push_pull_mask);
    chip->push_pull_set = !result;
    return result;
}

int board_io_mapped_set(board_io_mapped_expander_t *chip, int pin, bool level)
{
    const board_io_expander_map_t *map = chip->map;
    if (pin < 0 || pin >= map->pins) {
        return BOARD_IO_MAPPED_RANGE;
    }
    int port = pin / 8, result = 0;
    uint8_t bit = (uint8_t) (1u << (pin % 8));
    if (port == 0 && map->push_pull_register >= 0 && !chip->push_pull_set) {
        result = push_pull_enable(chip);
    }
    uint8_t output = level ? chip->output[port] | bit : chip->output[port] & ~bit;
    if (!result && output != chip->output[port]) {
        result = register_write(chip, (uint8_t) (map->output_register + port), output);
        chip->output[port] = result ? chip->output[port] : output;
    }
    uint8_t direction = map->one_is_output ? chip->direction[port] | bit : chip->direction[port] & ~bit;
    if (!result && direction != chip->direction[port]) {
        result = register_write(chip, (uint8_t) (map->direction_register + port), direction);
        chip->direction[port] = result ? chip->direction[port] : direction;
    }
    return result;
}

int board_io_bare_open(board_io_bare_expander_t *chip, board_io_expander_wire_t wire)
{
    *chip = (board_io_bare_expander_t) {.wire = wire, .port = 0xFF};
    return wire.present(wire.context);
}

int board_io_bare_set(board_io_bare_expander_t *chip, int pin, bool level)
{
    if (pin < 0 || pin >= 8) {
        return BOARD_IO_MAPPED_RANGE;
    }
    const uint8_t port = level ? (uint8_t) (chip->port | 1u << pin) : (uint8_t) (chip->port & ~(1u << pin));
    int result = chip->wire.write(chip->wire.context, &port, 1);
    chip->port = result ? chip->port : port;
    return result;
}

#if BOARD_IO_M5_EXPANDERS
/* The pins a chip really has, its DRIVE register, and its FUNCTION register (-1: none). */
static const struct {
    board_io_expander_kind_t kind;
    uint8_t                  pins, drive_register, i2c_config_register;
    int16_t                  function_register;
} M5_CHIPS[] = {
    {BOARD_IO_EXPANDER_M5IOE1, BOARD_IO_M5IOE1_PINS, BOARD_IO_M5IOE1_DRIVE_REGISTER, BOARD_IO_M5IOE1_I2C_CONFIG_REGISTER, -1},
    {BOARD_IO_EXPANDER_M5PM1, BOARD_IO_M5PM1_PINS, BOARD_IO_M5PM1_DRIVE_REGISTER, BOARD_IO_M5PM1_I2C_CONFIG_REGISTER, BOARD_IO_M5PM1_FUNCTION_REGISTER},
};

/* The M5_CHIPS row of `kind`, or the row count when it has none. */
static size_t m5_row(board_io_expander_kind_t kind)
{
    size_t row = 0;
    while (row < sizeof M5_CHIPS / sizeof M5_CHIPS[0] && M5_CHIPS[row].kind != kind) {
        row++;
    }
    return row;
}

uint8_t board_io_m5ioe1_address(int index)
{
    int strap = BOARD_IO_M5IOE1_STRAP_FIRST + index - 1;
    return index == 0 ? BOARD_IO_M5IOE1_ADDRESS : index > 0 && strap <= BOARD_IO_M5IOE1_STRAP_LAST ? (uint8_t) strap : 0;
}

int board_io_m5_open(board_io_mapped_expander_t *chip, const board_io_expander_map_t *map, board_io_expander_wire_t wire)
{
    *chip = (board_io_mapped_expander_t) {.map = map, .wire = wire};
    const bool named = map->identity_register >= 0;
    const uint8_t first = named ? (uint8_t) map->identity_register : (uint8_t) (map->direction_register + 1);
    uint8_t value = 0, output_high = 0;
    int result = wire.read(wire.context, first, &value);
    result = result ? wire.read(wire.context, first, &value) : 0;
    if (!result && !named) {
        result = wire.read(wire.context, (uint8_t) (map->output_register + 1), &output_high);
        if (!result && (value | output_high) & 0xC0) {
            chip->identity_read = value;
            return BOARD_IO_MAPPED_NOT_FOUND;
        }
    }
    result = result ? result : board_io_mapped_open(chip, map, wire);
    size_t row = m5_row(map->kind);
    /* Idle sleep off: a sleeping chip would refuse the first write after a pause, such as a reset's release. */
    return result || row == sizeof M5_CHIPS / sizeof M5_CHIPS[0] ? result : register_write(chip, M5_CHIPS[row].i2c_config_register, 0x00);
}

static int bits_clear(board_io_mapped_expander_t *chip, uint8_t register_index, uint8_t mask)
{
    uint8_t value = 0;
    int result = chip->wire.read(chip->wire.context, register_index, &value);
    return result || !(value & mask) ? result : register_write(chip, register_index, (uint8_t) (value & ~mask));
}

int board_io_m5_set(board_io_mapped_expander_t *chip, int pin, bool level)
{
    size_t row = m5_row(chip->map->kind);
    if (row == sizeof M5_CHIPS / sizeof M5_CHIPS[0] || pin < 0 || pin >= M5_CHIPS[row].pins) {
        return BOARD_IO_MAPPED_RANGE;
    }
    int result = board_io_mapped_set(chip, pin, level);
    const uint16_t bit = (uint16_t) (1u << pin);
    if (result || chip->pins_prepared & bit) {
        return result;
    }
    if (M5_CHIPS[row].function_register >= 0) {
        result = bits_clear(chip, (uint8_t) (M5_CHIPS[row].function_register + pin / 4), (uint8_t) (3u << (pin % 4 * 2)));
    }
    result = result ? result : bits_clear(chip, (uint8_t) (M5_CHIPS[row].drive_register + pin / 8), (uint8_t) (1u << (pin % 8)));
    chip->pins_prepared |= result ? 0 : bit;
    return result;
}
#endif

#if BOARD_IO_EXPANDER_HELPER
/* Elecrow's CrowPanel Advance 7.0 readme (version notes 1.2 and 1.3) and IDF Lesson03 main.c of each version: V1.2 0x05 dark, 0x06-0x09
 * then 0x10 full, which turns the screen on before any other step from dark, touch 0x19; V1.3-V1.5 0 brightest to 244 faintest, 245 dark, touch 250. V1.2's middle
 * steps rise in the readme's order, which no other document states. */
static const uint8_t REVISION_1_2_STEPS[] = {0x06, 0x07, 0x08, 0x09, 0x10};
static const board_io_helper_commands_t HELPERS[] = {
    {BOARD_IO_EXPANDER_STC8H1K28_V12, 0x05, 0x19, 0x06, 0x10, REVISION_1_2_STEPS, sizeof REVISION_1_2_STEPS, true},
    {BOARD_IO_EXPANDER_STC8H1K28_V13, 245, 250, 244, 0, NULL, 0, false},
};

const board_io_helper_commands_t *board_io_helper_commands_of(board_io_expander_kind_t kind)
{
    for (size_t entry = 0; entry < sizeof HELPERS / sizeof HELPERS[0]; entry++) {
        if (HELPERS[entry].kind == kind) {
            return &HELPERS[entry];
        }
    }
    return NULL;
}

uint8_t board_io_helper_byte(const board_io_helper_commands_t *commands, int level)
{
    if (level < 1) {
        return commands->off;
    }
    int above_floor = (level > 100 ? 100 : level) - 1;
    if (commands->steps) {
        return commands->steps[above_floor * commands->step_count / 100];
    }
    return (uint8_t) (commands->faintest + (commands->brightest - commands->faintest) * above_floor / 99);
}

static int helper_send(board_io_helper_expander_t *chip, uint8_t command)
{
    return chip->wire.write(chip->wire.context, &command, 1);
}

int board_io_helper_open(board_io_helper_expander_t *chip, const board_io_helper_commands_t *commands, board_io_expander_wire_t wire)
{
    *chip = (board_io_helper_expander_t) {.commands = commands, .wire = wire, .level = 100};
    return chip->wire.present(chip->wire.context);
}

int board_io_helper_dim(board_io_helper_expander_t *chip, int level)
{
    const board_io_helper_commands_t *commands = chip->commands;
    if (level < 1) {
        int result = helper_send(chip, commands->off);
        chip->lit = result ? chip->lit : false;
        return result;
    }
    level = level > 100 ? 100 : level;
    const uint8_t command = board_io_helper_byte(commands, level);
    int result = commands->full_first && !chip->lit && command != commands->brightest ? helper_send(chip, commands->brightest) : 0;
    result = result ? result : helper_send(chip, command);
    if (!result) {
        chip->level = level;
        chip->lit = true;
    }
    return result;
}

int board_io_helper_set(board_io_helper_expander_t *chip, int line, bool level)
{
    if (line == BOARD_IO_HELPER_BACKLIGHT_LINE) {
        return board_io_helper_dim(chip, level ? chip->level : 0);
    }
    if (line == BOARD_IO_HELPER_TOUCH_LINE) {
        return level ? helper_send(chip, chip->commands->touch_on) : 0;
    }
    return BOARD_IO_MAPPED_RANGE;
}
#endif
