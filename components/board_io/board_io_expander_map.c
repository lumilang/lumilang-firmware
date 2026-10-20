/* @req HW-161 */
#include "board_io_expander_map.h"

#include <string.h>

/* Awinic AW9523B V1.1.1 tables 1, 4-10: power-on drives all 16 pins from the AD strap levels, so read and never reset (0x7F); a 1 on port 0 floats until GPOMD (0x11 bit 4) is set. */
static const board_io_expander_map_t MAPS[] = {
    {.kind = BOARD_IO_EXPANDER_AW9523, .pins = 16, .output_register = BOARD_IO_AW9523_OUTPUT_REGISTER,
     .direction_register = BOARD_IO_AW9523_DIRECTION_REGISTER,
     .one_is_output = false, .identity_register = 0x10, .identity_value = 0x23, .push_pull_register = 0x11,
     .push_pull_mask = 0x10},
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
