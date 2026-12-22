/* @req DEV-44. board_io_motion.h's logic. */
#include "board_io_motion.h"

#include <stdlib.h>

#include "board_io_part.h"

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_MOTION_LSM6DS)
#define LSM6DS_BUILT 1   /* as board_io_part.c, which parses lsm6ds only then */
#else
#define LSM6DS_BUILT 0
#endif

#define COUNTS_PER_GRAVITY 16384   /* both chips at ±2 g: the BMI270's 16384, the LSM6DS3TR-C's 0.061 mg a count within 0.06 % */

enum {
    CHIP_IDENTITY_REGISTER = 0x00, ACCELERATION_DATA = 0x0C, INTERNAL_STATUS = 0x21, ACCELERATION_CONFIGURATION = 0x40,
    ACCELERATION_RANGE = 0x41, INITIALIZATION_CONTROL = 0x59, INITIALIZATION_ADDRESS = 0x5B, INITIALIZATION_DATA = 0x5E,
    POWER_CONFIGURATION = 0x7C, POWER_CONTROL = 0x7D, COMMAND = 0x7E,
};
enum {
    BMI270_IDENTITY = 0x24, SOFT_RESET = 0xB6, STATUS_MASK = 0x0F, STATUS_CONFIGURED = 0x01,
    LOW_POWER_25_HERTZ = 0x26,   /* 25 Hz, four samples averaged, performance filter off */
    RANGE_2_G = 0x00, ACCELERATION_ON = 0x04, ADVANCED_POWER_SAVE = 0x01,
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

/* Both chips' wake: `power` written `awake` while resting and 0 while lit, x, y and z read from `acceleration` on. */
static uint32_t moved(board_io_motion_t *motion, bool resting, uint32_t now_milliseconds, uint8_t acceleration, uint8_t power, uint8_t awake)
{
    uint8_t data[6];
    if ((!resting && !motion->resting) || now_milliseconds - motion->sampled_milliseconds < BOARD_IO_MOTION_SAMPLE_MILLISECONDS) {
        return 0;
    }
    motion->sampled_milliseconds = now_milliseconds;   /* one transfer a period at most, a refused one too: each failure logs */
    if (resting != motion->resting) {
        if (write_register(motion, power, resting ? awake : 0)) {
            motion->resting = resting;
            motion->referenced = false;
        }
        return 0;
    }
    if (!motion->io.read(motion->io.context, acceleration, data, sizeof data)) {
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
    if (largest_change <= BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY * COUNTS_PER_GRAVITY / 1000
        || now_milliseconds - motion->woken_milliseconds < BOARD_IO_MOTION_WAKE_MILLISECONDS) {
        return 0;
    }
    motion->woken_milliseconds = now_milliseconds;
    motion->referenced = false;   /* the next reading is the new rest */
    return (uint32_t) largest_change * 1000 / COUNTS_PER_GRAVITY;
}

uint32_t board_io_motion_moved(board_io_motion_t *motion, bool resting, uint32_t now_milliseconds)
{
    return moved(motion, resting, now_milliseconds, ACCELERATION_DATA, POWER_CONTROL, ACCELERATION_ON);
}

#if LSM6DS_BUILT   /* else moved() has one caller, inlined as before */
enum {
    LSM6DS_IDENTITY_REGISTER = 0x0F, LSM6DS_ACCELERATION_CONTROL = 0x10, LSM6DS_CONTROL_3 = 0x12, LSM6DS_CONTROL_6 = 0x15,
    LSM6DS_ACCELERATION_DATA = 0x28,
};
enum {
    LSM6DS3TR_C_IDENTITY = 0x6A, LSM6DS_SOFTWARE_RESET = 0x01, LSM6DS_ADDRESS_INCREMENT = 0x04, LSM6DS_BLOCK_DATA_UPDATE = 0x40,
    LSM6DS_HIGH_PERFORMANCE_OFF = 0x10,   /* CTRL6_C's XL_HM_MODE: 12.5-52 Hz run in low-power mode */
    LSM6DS_LOW_POWER_26_HERTZ = 0x20,    /* CTRL1_XL: 26 Hz, ±2 g; 0 powers the accelerometer down */
};

bool board_io_motion_lsm6ds_start(board_io_motion_t *motion, const board_io_motion_io_t *io)
{
    uint8_t identity = 0, control = LSM6DS_SOFTWARE_RESET;
    *motion = (board_io_motion_t) {.io = *io};
    if (!io->read(io->context, LSM6DS_IDENTITY_REGISTER, &identity, 1) || identity != LSM6DS3TR_C_IDENTITY
        || !write_register(motion, LSM6DS_CONTROL_3, LSM6DS_SOFTWARE_RESET)) {
        return false;
    }
    for (int attempt = 0; attempt < 5 && (control & LSM6DS_SOFTWARE_RESET); attempt++) {   /* the chip clears the bit when done */
        io->wait(io->context, 1);
        if (!io->read(io->context, LSM6DS_CONTROL_3, &control, 1)) {
            return false;
        }
    }
    /* The reset leaves both sensors powered down; one 6-byte read then holds x, y and z of one sample. */
    return !(control & LSM6DS_SOFTWARE_RESET)
        && write_register(motion, LSM6DS_CONTROL_3, LSM6DS_BLOCK_DATA_UPDATE | LSM6DS_ADDRESS_INCREMENT)
        && write_register(motion, LSM6DS_CONTROL_6, LSM6DS_HIGH_PERFORMANCE_OFF);
}

uint32_t board_io_motion_lsm6ds_moved(board_io_motion_t *motion, bool resting, uint32_t now_milliseconds)
{
    return moved(motion, resting, now_milliseconds, LSM6DS_ACCELERATION_DATA, LSM6DS_ACCELERATION_CONTROL, LSM6DS_LOW_POWER_26_HERTZ);
}
#endif

static bool names_motion_sensor(const char *parts)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse(parts, entries);
    return board_io_part_find(entries, count, BOARD_IO_PART_BMI270) != NULL
        || (LSM6DS_BUILT && board_io_part_find(entries, count, BOARD_IO_PART_LSM6DS) != NULL);
}

const char *board_io_motion_parts(const char *line_parts, const char *board_file_parts)
{
    if (names_motion_sensor(line_parts)) {
        return line_parts;
    }
    return line_parts[0] && names_motion_sensor(board_file_parts) ? board_file_parts : NULL;
}
