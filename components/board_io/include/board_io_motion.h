/* @req DEV-44 @req DEV-68. A BMI270, LSM6DS3TR-C, QMI8658, ICM-42607-P, KXTJ3-1057 or BMA530, sampled every BOARD_IO_MOTION_SAMPLE_MILLISECONDS: motion wakes a
 * resting screen, and how the panel is held and whether it is moved are readings. IDF-free over a register callback. Register facts:
 * Bosch's BMI270_SensorAPI at deps/bmi270.json's commit; ST DocID030071 Rev 3 (9.12-9.18, 9.35); QST 13-52-25 Rev A (5.2-5.9, 7.4);
 * TDK DS-000451 rev 1.0, whose registers the ICM-42607-P shares; ROHM KXTJ3-1057 Rev. 7.0; Bosch BST-BMA530-DS000-04. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io_part.h"
#include "board_io_registers.h"

#define BOARD_IO_MOTION_CONFIGURATION_BYTES 328   /* bmi270_maximum_fifo_config_file */
#define BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY 80   /* any axis this far from where it rested */
#define BOARD_IO_MOTION_SAMPLE_MILLISECONDS 100
#define BOARD_IO_MOTION_WAKE_MILLISECONDS 1000    /* at most one wake in this time */
#define BOARD_IO_MOTION_FACING_MILLIGRAVITY 800   /* one axis carries this much of gravity: within about 37 degrees of it */
#define BOARD_IO_MOTION_SETTLE_MILLISECONDS 1000  /* a new way of being held counts once it held this long */
#define BOARD_IO_MOTION_STILL_MILLISECONDS 5000   /* no motion this long: no longer being moved */

/* The chip axis that points up, as the accelerometer feels gravity: +1 g on it at rest. */
typedef enum {
    BOARD_IO_MOTION_FACING_NONE, BOARD_IO_MOTION_FACING_X_UP, BOARD_IO_MOTION_FACING_X_DOWN, BOARD_IO_MOTION_FACING_Y_UP,
    BOARD_IO_MOTION_FACING_Y_DOWN, BOARD_IO_MOTION_FACING_Z_UP, BOARD_IO_MOTION_FACING_Z_DOWN,
} board_io_motion_facing_t;

typedef struct {
    board_io_registers_t io;
    uint32_t sampled_milliseconds, woken_milliseconds, candidate_milliseconds;
    int16_t reference[3];   /* the first reading of a rest, in mg */
    bool referenced, moving;
    uint8_t candidate, facing;   /* board_io_motion_facing_t: the one seen last, the one that held */
    uint8_t acceleration;        /* the first data register of x, y and z at 2 g */
    bool high_byte_first;
} board_io_motion_t;

/* Identity, reset, the maker's configuration (BOARD_IO_MOTION_CONFIGURATION_BYTES of it), then the accelerometer on in its
 * low-power mode; false when the chip does not answer as a BMI270 or does not take the configuration. */
bool board_io_motion_start(board_io_motion_t *motion, const board_io_registers_t *io, const uint8_t *configuration);

/* Identity, soft reset, little-endian reads, then the accelerometer alone at ±2 g in its 21 Hz low-power mode; false when the
 * chip does not answer as a QMI8658 or does not finish its reset. Its own wake on motion is left off: in it the chip makes no
 * data (datasheet section 6), which the readings need. */
bool board_io_motion_qmi8658_start(board_io_motion_t *motion, const board_io_registers_t *io);

/* Identity (ICM-42607-P or ICM-42670-P), then the accelerometer at 2 g and 25 Hz in its low-power mode, the gyroscope left
 * off; false when the chip does not answer as one. */
bool board_io_motion_icm42670_start(board_io_motion_t *motion, const board_io_registers_t *io);

/* Identity, software reset, block data update, then the accelerometer at ±2 g and 26 Hz in its low-power mode; false when the
 * chip does not answer as an LSM6DS3TR-C or does not finish its reset. */
bool board_io_motion_lsm6ds_start(board_io_motion_t *motion, const board_io_registers_t *io);

/* Identity, then register writes alone that end with the accelerometer at ±2 g and about 25 Hz, for a chip with a row in
 * board_io_motion.c's table (KXTJ3, BMA530); false when it does not answer as that chip or the image has no row for it. */
bool board_io_motion_row_start(board_io_motion_t *motion, const board_io_registers_t *io, board_io_part_chip_t chip);

/* Every UI pass: reads the chip once a sample period and answers how far in thousandths of gravity (mg) the panel moved, at
 * most once in BOARD_IO_MOTION_WAKE_MILLISECONDS, else 0. */
uint32_t board_io_motion_moved(board_io_motion_t *motion, uint32_t now_milliseconds);

/* One sample of any chip, in mg per chip axis, into the readings; what board_io_motion_moved() answers. */
uint32_t board_io_motion_feed(board_io_motion_t *motion, const int16_t milligravity[3], uint32_t now_milliseconds);

/* The way up that held BOARD_IO_MOTION_SETTLE_MILLISECONDS, NONE before one did; and whether a motion came within
 * BOARD_IO_MOTION_STILL_MILLISECONDS. */
board_io_motion_facing_t board_io_motion_facing(const board_io_motion_t *motion);
bool board_io_motion_moving(board_io_motion_t *motion, uint32_t now_milliseconds);

/* How the panel is held, in the order of the reading table's orientations (panel/main/reading.h, asserted where they meet). */
typedef enum {
    BOARD_IO_MOTION_PORTRAIT, BOARD_IO_MOTION_LANDSCAPE, BOARD_IO_MOTION_PORTRAIT_FLIPPED, BOARD_IO_MOTION_LANDSCAPE_FLIPPED,
    BOARD_IO_MOTION_FACE_UP, BOARD_IO_MOTION_FACE_DOWN, BOARD_IO_MOTION_UNKNOWN,
} board_io_motion_orientation_t;

/* `facing` named in the screen's frame (chip x to the screen's right, y to its top, z out of the glass); UNKNOWN for NONE. A
 * quarter turn clockwise from upright is landscape on a screen wired taller than wide, portrait on one wired wider. */
board_io_motion_orientation_t board_io_motion_orientation(board_io_motion_facing_t facing, bool wired_wide);

/* The chips board_io_part_source() looks for to open a motion sensor. */
#define BOARD_IO_MOTION_CHIPS (BOARD_IO_PART_BIT(BOARD_IO_PART_BMI270) | BOARD_IO_PART_BIT(BOARD_IO_PART_LSM6DS) \
                               | BOARD_IO_PART_BIT(BOARD_IO_PART_QMI8658) | BOARD_IO_PART_BIT(BOARD_IO_PART_ICM42670) \
                               | BOARD_IO_PART_BIT(BOARD_IO_PART_KXTJ3) | BOARD_IO_PART_BIT(BOARD_IO_PART_BMA530))

#ifdef ESP_PLATFORM
#include "driver/i2c_master.h"

/* board_io_motion_start() over `device` with the configuration the build fetched. */
bool board_io_motion_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);

/* The other chips' starts over `device`. */
bool board_io_motion_lsm6ds_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);
bool board_io_motion_qmi8658_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);
bool board_io_motion_icm42670_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);
bool board_io_motion_kxtj3_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);
bool board_io_motion_bma530_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);
#endif
