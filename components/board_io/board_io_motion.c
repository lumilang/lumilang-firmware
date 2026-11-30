/* @req DEV-44. board_io_motion.h's logic. */
#include "board_io_motion.h"

#include <stdlib.h>

#include "board_io_part.h"

enum {
    CHIP_IDENTITY_REGISTER = 0x00, ACCELERATION_DATA = 0x0C, INTERNAL_STATUS = 0x21, ACCELERATION_CONFIGURATION = 0x40,
    ACCELERATION_RANGE = 0x41, INITIALIZATION_CONTROL = 0x59, INITIALIZATION_ADDRESS = 0x5B, INITIALIZATION_DATA = 0x5E,
    POWER_CONFIGURATION = 0x7C, POWER_CONTROL = 0x7D, COMMAND = 0x7E,
};
enum {
    BMI270_IDENTITY = 0x24, SOFT_RESET = 0xB6, STATUS_MASK = 0x0F, STATUS_CONFIGURED = 0x01,
    LOW_POWER_25_HERTZ = 0x26,   /* 25 Hz, four samples averaged, performance filter off */
    RANGE_2_G = 0x00, COUNTS_PER_G = 16384, ACCELERATION_ON = 0x04, ADVANCED_POWER_SAVE = 0x01,
};

static bool write_register(const board_io_motion_t *motion, uint8_t register_address, uint8_t value)
{
    return motion->io.write(motion->io.context, register_address, &value, 1);
}

/* Reset, the configuration written, then true once the chip says it runs it. */
static bool configure(const board_io_motion_t *motion, const uint8_t *configuration)
{
    static const uint8_t first_address[2] = {0, 0};
    const board_io_motion_io_t *io = &motion->io;
    uint8_t status = 0;
    if (!write_register(motion, COMMAND, SOFT_RESET)) {
        return false;
    }
    io->wait(io->context, 2);   /* the reset takes 2 ms */
    if (!write_register(motion, POWER_CONFIGURATION, 0)) {   /* power save off while loading */
        return false;
    }
    io->wait(io->context, 1);   /* 450 us before the next write */
    if (!write_register(motion, INITIALIZATION_CONTROL, 0)
        || !io->write(io->context, INITIALIZATION_ADDRESS, first_address, sizeof first_address)
        || !io->write(io->context, INITIALIZATION_DATA, configuration, BOARD_IO_MOTION_CONFIGURATION_BYTES)
        || !write_register(motion, INITIALIZATION_CONTROL, 1)) {
        return false;
    }
    for (int attempt = 0; attempt < 15 && (status & STATUS_MASK) != STATUS_CONFIGURED; attempt++) {
        io->wait(io->context, 10);
        if (!io->read(io->context, INTERNAL_STATUS, &status, 1)) {
            return false;
        }
    }
    return (status & STATUS_MASK) == STATUS_CONFIGURED;
}

bool board_io_motion_start(board_io_motion_t *motion, const board_io_motion_io_t *io, const uint8_t *configuration)
{
    uint8_t identity = 0;
    *motion = (board_io_motion_t) {.io = *io};
    /* Power save last: once on, writes need 450 us between them, which one write per state change always has. */
    return io->read(io->context, CHIP_IDENTITY_REGISTER, &identity, 1) && identity == BMI270_IDENTITY && configure(motion, configuration)
        && write_register(motion, ACCELERATION_CONFIGURATION, LOW_POWER_25_HERTZ) && write_register(motion, ACCELERATION_RANGE, RANGE_2_G)
        && write_register(motion, POWER_CONTROL, 0) && write_register(motion, POWER_CONFIGURATION, ADVANCED_POWER_SAVE);
}

uint32_t board_io_motion_moved(board_io_motion_t *motion, bool resting, uint32_t now_milliseconds)
{
    uint8_t data[6];
    if ((!resting && !motion->resting) || now_milliseconds - motion->sampled_milliseconds < BOARD_IO_MOTION_SAMPLE_MILLISECONDS) {
        return 0;
    }
    motion->sampled_milliseconds = now_milliseconds;   /* one transfer a period at most, a refused one too: each failure logs */
    if (resting != motion->resting) {
        if (write_register(motion, POWER_CONTROL, resting ? ACCELERATION_ON : 0)) {
            motion->resting = resting;
            motion->referenced = false;
        }
        return 0;
    }
    if (!motion->io.read(motion->io.context, ACCELERATION_DATA, data, sizeof data)) {
        return 0;
    }
    int largest_change = 0;
    for (int axis = 0; axis < 3; axis++) {
        int16_t counts = (int16_t) (data[2 * axis] | data[2 * axis + 1] << 8);
        if (!motion->referenced) {
            motion->reference[axis] = counts;
        } else if (abs(counts - motion->reference[axis]) > largest_change) {
            largest_change = abs(counts - motion->reference[axis]);
        }
    }
    motion->referenced = true;
    if (largest_change <= BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY * COUNTS_PER_G / 1000
        || now_milliseconds - motion->woken_milliseconds < BOARD_IO_MOTION_WAKE_MILLISECONDS) {
        return 0;
    }
    motion->woken_milliseconds = now_milliseconds;
    motion->referenced = false;   /* the next reading is the new rest */
    return (uint32_t) largest_change * 1000 / COUNTS_PER_G;
}

static bool names_motion_sensor(const char *parts)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    return board_io_part_find(entries, board_io_part_parse(parts, entries), BOARD_IO_PART_BMI270) != NULL;
}

const char *board_io_motion_parts(const char *line_parts, const char *board_file_parts)
{
    if (names_motion_sensor(line_parts)) {
        return line_parts;
    }
    return line_parts[0] && names_motion_sensor(board_file_parts) ? board_file_parts : NULL;
}
