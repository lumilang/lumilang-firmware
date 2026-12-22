/* @req DEV-44. Wake on motion from a BMI270 or an LSM6DS3TR-C: configured once at start, suspended while the screen is lit,
 * polled while it rests (dim or off). The logic is IDF-free over a register callback, so plain cc tests it with a fake sensor.
 * Register facts: Bosch's BMI270_SensorAPI (bmi2.c, bmi2_defs.h) at deps/bmi270.json's commit; ST's LSM6DS3TR-C datasheet
 * (DocID030071 Rev 3, sections 9.12-9.18 and 9.35), as ST's lsm6ds3tr-c-pid (BSD-3-Clause) names the registers. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOARD_IO_MOTION_CONFIGURATION_BYTES 328   /* bmi270_maximum_fifo_config_file */
#define BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY 80   /* any axis this far from where it rested */
#define BOARD_IO_MOTION_SAMPLE_MILLISECONDS 100
#define BOARD_IO_MOTION_WAKE_MILLISECONDS 1000    /* at most one wake in this time */

typedef struct {
    void *context;
    bool (*read)(void *context, uint8_t register_address, uint8_t *data, size_t length);
    bool (*write)(void *context, uint8_t register_address, const uint8_t *data, size_t length);
    void (*wait)(void *context, uint32_t milliseconds);
} board_io_motion_io_t;

typedef struct {
    board_io_motion_io_t io;
    uint32_t sampled_milliseconds, woken_milliseconds;
    int16_t reference[3];   /* the first reading of a rest */
    bool resting, referenced;
} board_io_motion_t;

/* Identity, reset, the maker's configuration (BOARD_IO_MOTION_CONFIGURATION_BYTES of it), then accelerometer suspended;
 * false when the chip does not answer as a BMI270 or does not take the configuration. */
bool board_io_motion_start(board_io_motion_t *motion, const board_io_motion_io_t *io, const uint8_t *configuration);

/* Every UI pass, with `resting` while the screen is dim or off: how far in thousandths of gravity (mg) the panel moved when that wakes it, else 0. */
uint32_t board_io_motion_moved(board_io_motion_t *motion, bool resting, uint32_t now_milliseconds);

/* Identity, software reset, block data update and the accelerometer's low-power mode, then the accelerometer powered down;
 * false when the chip does not answer as an LSM6DS3TR-C or does not finish its reset. */
bool board_io_motion_lsm6ds_start(board_io_motion_t *motion, const board_io_motion_io_t *io);

/* board_io_motion_moved() for a sensor board_io_motion_lsm6ds_start() started. */
uint32_t board_io_motion_lsm6ds_moved(board_io_motion_t *motion, bool resting, uint32_t now_milliseconds);

/* The `part=` text to open the sensor from: the line's, else the board file's for a line that names other parts but no motion
 * sensor this build drives; NULL when neither declares one, and then no bus is touched. */
const char *board_io_motion_parts(const char *line_parts, const char *board_file_parts);

#ifdef ESP_PLATFORM
#include "driver/i2c_master.h"

/* board_io_motion_start() over `device` with the configuration the build fetched. */
bool board_io_motion_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);

/* board_io_motion_lsm6ds_start() over `device`. */
bool board_io_motion_lsm6ds_open(board_io_motion_t *motion, i2c_master_dev_handle_t device);
#endif
