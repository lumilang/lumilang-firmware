#pragma once
/* @req HW-172 @req DEV-67. A `part=` chip's device on its bus (the touch pair or its own pins) leased from board_io
 * (HW-159), and its transfers: the bus side every part driver shares, so each keeps only its chip's logic.
 * ESP only but for the names a driver calls, which a host test answers with a fake chip. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io_part.h"

/* `part` is the i2c_part_t below. `out` written, then `in` read after a repeated start; either may be empty, `out` only in an image
 * with a sensor on its board (CONFIG_PANEL_SENSOR_ON_BOARD). */
bool i2c_part_transfer(void *part, const uint8_t *out, size_t out_size, uint8_t *in, size_t in_size);
/* One 16-bit register, in the byte order the part was opened with. */
bool i2c_part_read_word(void *part, uint8_t register_index, uint16_t *value);
bool i2c_part_write_word(void *part, uint8_t register_index, uint16_t value);
bool i2c_part_write_byte(void *part, uint8_t register_index, uint8_t value);

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/i2c_master.h"

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t device;
    board_io_part_t part;   /* the line's entry */
    bool low_byte_first;    /* the chip's byte order on the bus */
} i2c_part_t;

/* The part of kind `chip` that `parts` names, opened on its bus at 400 kHz and held in a new zeroed block of `size`
 * bytes whose first member is an i2c_part_t: the driver keeps its state after it, so a board whose line names no such part
 * holds no static RAM for one. NULL when `parts` names none (silently) or the bus or the heap gives nothing (a warning). */
void *i2c_part_open(size_t size, const char *parts, board_io_part_chip_t chip, bool low_byte_first, int touch_sda, int touch_scl);
/* What i2c_part_open() took, the block included. */
void i2c_part_close(i2c_part_t *handle);
/* Boot: warns of each part `parts` names that this image takes but has no driver for. */
void i2c_part_warn_undriven(const char *parts);
/* One warning for every part driver: the part's address and why. */
void i2c_part_warn(uint8_t address, const char *why);
#endif
