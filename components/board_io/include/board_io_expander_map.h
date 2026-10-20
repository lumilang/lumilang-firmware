/* @req HW-161. A register-bank IO expander as data, driven by one engine whose I2C bytes the host tests with no ESP-IDF. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io.h"

/* Port 0 holds pins 0-7 and port 1 pins 8-15; a port's registers sit one above port 0's. */
typedef struct {
    board_io_expander_kind_t kind;
    uint8_t                  pins;
    uint8_t                  output_register;
    uint8_t                  direction_register;
    bool                     one_is_output;       /* else a 1 in the direction register releases the pin */
    int16_t                  identity_register;   /* -1: none */
    uint8_t                  identity_value;
    int16_t                  push_pull_register;  /* -1: port 0 always drives; else a 1 there floats until the mask is set */
    uint8_t                  push_pull_mask;
} board_io_expander_map_t;

/* bytes[0] is the register, the rest its values. Nonzero is the bus's own error, passed up unchanged. */
typedef struct {
    void *context;
    int (*write)(void *context, const uint8_t *bytes, size_t count);
    int (*read)(void *context, uint8_t register_index, uint8_t *value);
} board_io_expander_wire_t;

enum { BOARD_IO_MAPPED_NOT_FOUND = -1, BOARD_IO_MAPPED_RANGE = -2 };

typedef struct {
    const board_io_expander_map_t *map;
    board_io_expander_wire_t       wire;
    uint8_t                        output[2], direction[2];   /* as last read or written */
    uint8_t                        identity_read;
    bool                           push_pull_set;
} board_io_mapped_expander_t;

/* NULL for a kind this engine does not drive. */
const board_io_expander_map_t *board_io_expander_map_of(board_io_expander_kind_t kind);
/* Reads identity, output and direction and writes nothing: the levels the last boot left stay. NOT_FOUND on another identity. */
int board_io_mapped_open(board_io_mapped_expander_t *chip, const board_io_expander_map_t *map,
                         board_io_expander_wire_t wire);
/* Output latch first, then direction, so the pin never takes a stale level; a write already in the registers is skipped. */
int board_io_mapped_set(board_io_mapped_expander_t *chip, int pin, bool level);
