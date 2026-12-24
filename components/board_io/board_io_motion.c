/* @req DEV-44 @req DEV-68. board_io_motion.h's logic. */
#include "board_io_motion.h"

#include <stdlib.h>


#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#define HIGH_BYTE_FIRST_BUILT CONFIG_BOARD_IO_MOTION_ICM42670
#ifndef CONFIG_BOARD_IO_MOTION_ICM42670
#define CONFIG_BOARD_IO_MOTION_ICM42670 0
#endif
#else
#define HIGH_BYTE_FIRST_BUILT 1
#endif
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_MOTION_KXTJ3)
#define KXTJ3_BUILT 1
#else
#define KXTJ3_BUILT 0
#endif
#if !defined(ESP_PLATFORM) || defined(CONFIG_BOARD_IO_MOTION_BMA530)
#define BMA530_BUILT 1
#else
#define BMA530_BUILT 0
#endif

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
    const board_io_registers_t *io = &motion->io;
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

bool board_io_motion_start(board_io_motion_t *motion, const board_io_registers_t *io, const uint8_t *configuration)
{
    uint8_t identity = 0;
    *motion = (board_io_motion_t) {.io = *io, .acceleration = ACCELERATION_DATA};
    /* Power save last: once on, writes need 450 us between them, which one write per state change always has. */
    return io->read(io->context, CHIP_IDENTITY_REGISTER, &identity, 1) && identity == BMI270_IDENTITY && configure(motion, configuration)
        && write_register(motion, ACCELERATION_CONFIGURATION, LOW_POWER_25_HERTZ) && write_register(motion, ACCELERATION_RANGE, RANGE_2_G)
        && write_register(motion, POWER_CONTROL, ACCELERATION_ON) && write_register(motion, POWER_CONFIGURATION, ADVANCED_POWER_SAVE);
}

/* The axis that carries BOARD_IO_MOTION_FACING_MILLIGRAVITY, NONE while none does (tilted between two, or shaken). */
static board_io_motion_facing_t facing_of(const int16_t milligravity[3])
{
    for (int axis = 0; axis < 3; axis++) {
        if (abs(milligravity[axis]) >= BOARD_IO_MOTION_FACING_MILLIGRAVITY) {
            return (board_io_motion_facing_t) (BOARD_IO_MOTION_FACING_X_UP + 2 * axis + (milligravity[axis] < 0));
        }
    }
    return BOARD_IO_MOTION_FACING_NONE;
}

uint32_t board_io_motion_feed(board_io_motion_t *motion, const int16_t milligravity[3], uint32_t now_milliseconds)
{
    board_io_motion_facing_t facing = facing_of(milligravity);
    if (facing != motion->candidate) {
        motion->candidate = (uint8_t) facing;
        motion->candidate_milliseconds = now_milliseconds;
    } else if (facing && now_milliseconds - motion->candidate_milliseconds >= BOARD_IO_MOTION_SETTLE_MILLISECONDS) {
        motion->facing = (uint8_t) facing;
    }
    int largest_change = 0;
    for (int axis = 0; axis < 3; axis++) {
        if (!motion->referenced) {
            motion->reference[axis] = milligravity[axis];
        } else if (abs(milligravity[axis] - motion->reference[axis]) > largest_change) {
            largest_change = abs(milligravity[axis] - motion->reference[axis]);
        }
    }
    motion->referenced = true;
    if (largest_change <= BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY
        || now_milliseconds - motion->woken_milliseconds < BOARD_IO_MOTION_WAKE_MILLISECONDS) {
        return 0;
    }
    motion->woken_milliseconds = now_milliseconds;
    motion->moving = true;
    motion->referenced = false;   /* the next reading is the new rest */
    return (uint32_t) largest_change;
}

uint32_t board_io_motion_moved(board_io_motion_t *motion, uint32_t now_milliseconds)
{
    uint8_t data[6];
    int16_t milligravity[3];
    if (now_milliseconds - motion->sampled_milliseconds < BOARD_IO_MOTION_SAMPLE_MILLISECONDS) {
        return 0;
    }
    motion->sampled_milliseconds = now_milliseconds;   /* one transfer a period at most, a refused one too: each failure logs */
    if (!motion->io.read(motion->io.context, motion->acceleration, data, sizeof data)) {
        return 0;
    }
    int high = HIGH_BYTE_FIRST_BUILT && motion->high_byte_first ? 0 : 1;   /* a constant in an image without such a chip */
    for (int axis = 0; axis < 3; axis++) {
        int16_t counts = (int16_t) (data[2 * axis + high] << 8 | data[2 * axis + !high]);
        if (!high && counts == INT16_MIN) {
            return 0;   /* the ICM's mark for no sample yet, in its first 10 ms */
        }
        milligravity[axis] = (int16_t) (counts * 1000 / COUNTS_PER_G);
    }
    return board_io_motion_feed(motion, milligravity, now_milliseconds);
}

enum {
    QMI8658_IDENTITY_REGISTER = 0x00, QMI8658_CONTROL_1 = 0x02, QMI8658_CONTROL_2 = 0x03, QMI8658_CONTROL_7 = 0x08,
    QMI8658_ACCELERATION_DATA = 0x35, QMI8658_RESET_RESULT = 0x4D, QMI8658_RESET = 0x60,
};
enum {
    QMI8658_IDENTITY = 0x05, QMI8658_SOFT_RESET = 0xB0, QMI8658_RESET_DONE = 0x80, QMI8658_RESET_MILLISECONDS = 15,
    QMI8658_ADDRESS_INCREMENT = 0x40,          /* CTRL1: auto increment, little-endian (BE clear), both interrupt pins high-Z */
    QMI8658_LOW_POWER_21_HERTZ = 0x0D,         /* CTRL2: ±2 g, 21 Hz low power, which needs the gyroscope off */
    QMI8658_ACCELERATION_ON = 0x01,            /* CTRL7: the accelerometer alone */
};

bool board_io_motion_qmi8658_start(board_io_motion_t *motion, const board_io_registers_t *io)
{
    uint8_t identity = 0, reset = 0;
    *motion = (board_io_motion_t) {.io = *io, .acceleration = QMI8658_ACCELERATION_DATA};
    if (!io->read(io->context, QMI8658_IDENTITY_REGISTER, &identity, 1) || identity != QMI8658_IDENTITY
        || !write_register(motion, QMI8658_RESET, QMI8658_SOFT_RESET)) {
        return false;
    }
    io->wait(io->context, QMI8658_RESET_MILLISECONDS);   /* read the result at once: enabling a sensor overwrites it */
    return io->read(io->context, QMI8658_RESET_RESULT, &reset, 1) && reset == QMI8658_RESET_DONE
        && write_register(motion, QMI8658_CONTROL_1, QMI8658_ADDRESS_INCREMENT)
        && write_register(motion, QMI8658_CONTROL_2, QMI8658_LOW_POWER_21_HERTZ) && write_register(motion, QMI8658_CONTROL_7, QMI8658_ACCELERATION_ON);
}

enum { ICM42670_ACCELERATION_DATA = 0x0B, ICM42670_POWER = 0x1F, ICM42670_ACCELERATION_CONFIGURATION = 0x21, ICM42670_IDENTITY_REGISTER = 0x75 };
enum {
    ICM42607_IDENTITY = 0x60, ICM42670_IDENTITY = 0x67,
    ICM42670_RANGE_2_G_25_HERTZ = 0x6B,   /* ACCEL_UI_FS_SEL 3: 2 g, 16384 counts a g as the BMI270's; ACCEL_ODR 11: 25 Hz */
    ICM42670_ACCELERATION_LOW_POWER = 0x02,   /* ACCEL_MODE low power on the wake-up oscillator, gyroscope off */
};

bool board_io_motion_icm42670_start(board_io_motion_t *motion, const board_io_registers_t *io)
{
    uint8_t identity = 0;
    *motion = (board_io_motion_t) {.io = *io, .acceleration = ICM42670_ACCELERATION_DATA, .high_byte_first = true};
    /* The rate before the mode: low power refuses only rates of 200 Hz and up with heavy averaging. */
    return io->read(io->context, ICM42670_IDENTITY_REGISTER, &identity, 1) && (identity == ICM42607_IDENTITY || identity == ICM42670_IDENTITY)
        && write_register(motion, ICM42670_ACCELERATION_CONFIGURATION, ICM42670_RANGE_2_G_25_HERTZ)
        && write_register(motion, ICM42670_POWER, ICM42670_ACCELERATION_LOW_POWER);
}

enum {
    LSM6DS_IDENTITY_REGISTER = 0x0F, LSM6DS_ACCELERATION_CONTROL = 0x10, LSM6DS_CONTROL_3 = 0x12, LSM6DS_CONTROL_6 = 0x15,
    LSM6DS_ACCELERATION_DATA = 0x28,
};
enum {
    LSM6DS3TR_C_IDENTITY = 0x6A, LSM6DS_SOFTWARE_RESET = 0x01, LSM6DS_ADDRESS_INCREMENT = 0x04, LSM6DS_BLOCK_DATA_UPDATE = 0x40,
    LSM6DS_HIGH_PERFORMANCE_OFF = 0x10,   /* CTRL6_C's XL_HM_MODE: 12.5-52 Hz run in low-power mode */
    LSM6DS_LOW_POWER_26_HERTZ = 0x20,    /* CTRL1_XL: 26 Hz, ±2 g; 0 powers the accelerometer down */
};

bool board_io_motion_lsm6ds_start(board_io_motion_t *motion, const board_io_registers_t *io)
{
    uint8_t identity = 0, control = LSM6DS_SOFTWARE_RESET;
    *motion = (board_io_motion_t) {.io = *io, .acceleration = LSM6DS_ACCELERATION_DATA};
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
        && write_register(motion, LSM6DS_CONTROL_6, LSM6DS_HIGH_PERFORMANCE_OFF)
        && write_register(motion, LSM6DS_ACCELERATION_CONTROL, LSM6DS_LOW_POWER_26_HERTZ);
}

#if KXTJ3_BUILT || BMA530_BUILT
/* A chip started by its identity and register writes alone, read little-endian at 16384 counts a g. */
typedef struct {
    uint8_t chip, identity_register, identity, acceleration;
    bool selects_interface;   /* the BMA530: its first transfer picks I2C, unanswered, and 3 ms pass before the next */
    uint8_t writes;
    uint8_t write[4][2];      /* register and value, in order once the identity matches; the last turns the accelerometer on */
} row_t;

static const row_t ROWS[] = {
#if KXTJ3_BUILT
    /* KXTJ3-1057 Rev. 7.0: WHO_AM_I 0x0F reads 0x35; CTRL_REG1 0x1B to stand-by, DATA_CTRL_REG 0x21 at 25 Hz, then CTRL_REG1
     * PC1 | RES: running at ±2 g, 12 bits left-justified in XOUT_L/XOUT_H from 0x06. */
    {BOARD_IO_PART_KXTJ3, 0x0F, 0x35, 0x06, false, 3, {{0x1B, 0x00}, {0x21, 0x01}, {0x1B, 0xC0}}},
#endif
#if BMA530_BUILT
    /* BMA530 BST-BMA530-DS000-04, sections 3 and 4.2: CHIP_ID 0x00 reads 0xC2; ACC_CONF_0 0x30 off, ACC_CONF_1 0x31 at 25 Hz
     * with four samples averaged in low power, ACC_CONF_2 0x32 at ±2 g (its reset is ±8 g), ACC_CONF_0 on; ACC_DATA_0 from 0x18. */
    {BOARD_IO_PART_BMA530, 0x00, 0xC2, 0x18, true, 4, {{0x30, 0x00}, {0x31, 0x24}, {0x32, 0x0C}, {0x30, 0x0F}}},
#endif
};

bool board_io_motion_row_start(board_io_motion_t *motion, const board_io_registers_t *io, board_io_part_chip_t chip)
{
    for (size_t index = 0; index < sizeof ROWS / sizeof ROWS[0]; index++) {
        const row_t *row = &ROWS[index];
        uint8_t identity = 0;
        if (row->chip != chip) {
            continue;
        }
        *motion = (board_io_motion_t) {.io = *io, .acceleration = row->acceleration};
        if (row->selects_interface) {
            io->read(io->context, row->identity_register, &identity, 1);   /* unanswered, by design */
            io->wait(io->context, 3);
        }
        if (!io->read(io->context, row->identity_register, &identity, 1) || identity != row->identity) {
            return false;
        }
        for (int write = 0; write < row->writes; write++) {
            if (!write_register(motion, row->write[write][0], row->write[write][1])) {
                return false;
            }
        }
        return true;
    }
    return false;
}
#endif

board_io_motion_facing_t board_io_motion_facing(const board_io_motion_t *motion)
{
    return (board_io_motion_facing_t) motion->facing;
}

bool board_io_motion_moving(board_io_motion_t *motion, uint32_t now_milliseconds)
{
    if (motion->moving && now_milliseconds - motion->woken_milliseconds >= BOARD_IO_MOTION_STILL_MILLISECONDS) {
        motion->moving = false;
    }
    return motion->moving;
}

_Static_assert((BOARD_IO_MOTION_PORTRAIT ^ 1) == BOARD_IO_MOTION_LANDSCAPE && (BOARD_IO_MOTION_PORTRAIT_FLIPPED ^ 1) == BOARD_IO_MOTION_LANDSCAPE_FLIPPED,
               "a wide screen's name is the tall one's with its lowest bit flipped");

board_io_motion_orientation_t board_io_motion_orientation(board_io_motion_facing_t facing, bool wired_wide)
{
    /* Upright, upside down, a quarter turn clockwise (left edge up), counter-clockwise (right edge up), for a tall screen; a
     * wide one swaps portrait and landscape. */
    static const uint8_t TALL[] = {
        [BOARD_IO_MOTION_FACING_NONE] = BOARD_IO_MOTION_UNKNOWN,           [BOARD_IO_MOTION_FACING_X_UP] = BOARD_IO_MOTION_LANDSCAPE_FLIPPED,
        [BOARD_IO_MOTION_FACING_X_DOWN] = BOARD_IO_MOTION_LANDSCAPE,       [BOARD_IO_MOTION_FACING_Y_UP] = BOARD_IO_MOTION_PORTRAIT,
        [BOARD_IO_MOTION_FACING_Y_DOWN] = BOARD_IO_MOTION_PORTRAIT_FLIPPED, [BOARD_IO_MOTION_FACING_Z_UP] = BOARD_IO_MOTION_FACE_UP,
        [BOARD_IO_MOTION_FACING_Z_DOWN] = BOARD_IO_MOTION_FACE_DOWN,
    };
    board_io_motion_orientation_t orientation = (unsigned) facing < sizeof TALL ? (board_io_motion_orientation_t) TALL[facing] : BOARD_IO_MOTION_UNKNOWN;
    return wired_wide && orientation <= BOARD_IO_MOTION_LANDSCAPE_FLIPPED ? (board_io_motion_orientation_t) (orientation ^ 1) : orientation;
}
