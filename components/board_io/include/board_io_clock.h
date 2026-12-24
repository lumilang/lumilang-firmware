/* @req DEV-43. The clock chips' time registers to UTC seconds and back: the PCF8563 (and BM8563) and the PCF85063A share one
 * layout, the PCF85063A's two registers later and without a century bit. IDF-free, so plain cc tests it. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { BOARD_IO_CLOCK_PCF8563, BOARD_IO_CLOCK_PCF85063 } board_io_clock_chip_t;

/* Bytes to read from register 0: the control registers, then seconds to years. */
#define BOARD_IO_CLOCK_READ_MAX 11
/* What a write sends: the seconds register's address, then seconds to years. */
#define BOARD_IO_CLOCK_WRITE_SIZE 8

int board_io_clock_read_size(board_io_clock_chip_t chip);

/* The chip's registers from 0 as UTC seconds since 1970; false when the chip says its time is lost (VL/OS), is stopped, keeps
 * 12 hour time, or holds a value no calendar has. */
bool board_io_clock_decode(board_io_clock_chip_t chip, const uint8_t *registers, int64_t *seconds);

/* `seconds` as the write that sets the chip, its lost-time flag cleared; false outside the years the chip holds (2000-2199 on
 * the PCF8563, whose century bit counts the 2100s, 2000-2099 on the PCF85063A). */
bool board_io_clock_encode(board_io_clock_chip_t chip, int64_t seconds, uint8_t out[BOARD_IO_CLOCK_WRITE_SIZE]);

/* Whether a synced clock at `system_seconds` should be written to a chip reading `chip_seconds` (or none, `chip_valid` false):
 * more than 2 s apart, and at least an hour since the last write (`since_write_seconds` < 0 for never). */
bool board_io_clock_should_write(bool chip_valid, int64_t chip_seconds, int64_t system_seconds, int64_t since_write_seconds);
