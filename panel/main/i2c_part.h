#pragma once
/* @req HW-172. A `part=` chip's device on the touch pair leased from board_io (HW-159), and its 16-bit registers: the
 * bus side every part driver shares, so each keeps only its chip's logic. ESP only. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io_part.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/i2c_master.h"

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t device;
    board_io_part_t part;   /* the line's entry */
    bool low_byte_first;    /* the chip's byte order on the bus */
} i2c_part_t;

/* The part of kind `chip` that `parts` names, opened on the touch pair at 400 kHz and held in a new zeroed block of `size`
 * bytes whose first member is an i2c_part_t: the driver keeps its state after it, so a board whose line names no such part
 * holds no static RAM for one. NULL when `parts` names none (silently) or the pair or the heap gives nothing (a warning). */
void *i2c_part_open(size_t size, const char *parts, board_io_part_chip_t chip, bool low_byte_first, int touch_sda, int touch_scl);
/* What i2c_part_open() took, the block included. */
void i2c_part_close(i2c_part_t *handle);
/* One warning for every part driver: the part's address and why. */
void i2c_part_warn(uint8_t address, const char *why);
/* One register's word, as the drivers' io callbacks: `handle` is the i2c_part_t. */
bool i2c_part_read_word(void *handle, uint8_t register_index, uint16_t *value);
bool i2c_part_write_word(void *handle, uint8_t register_index, uint16_t value);
#endif
