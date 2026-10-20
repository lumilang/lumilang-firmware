/* @req HW-161 */
#include "board_io_expander_map.h"

/* Awinic AW9523B V1.1.1 tables 1, 4-10: power-on drives all 16 pins from the AD strap levels, so read and never reset (0x7F); a 1 on port 0 floats until GPOMD (0x11 bit 4) is set. */
static const board_io_expander_map_t MAPS[] = {
    {.kind = BOARD_IO_EXPANDER_AW9523, .pins = 16, .output_register = 0x02, .direction_register = 0x04,
     .one_is_output = false, .identity_register = 0x10, .identity_value = 0x23, .push_pull_register = 0x11,
     .push_pull_mask = 0x10},
};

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
