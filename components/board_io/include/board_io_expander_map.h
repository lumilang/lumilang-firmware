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

/* @req HW-152. Register numbers board_io's drivers and the probe's expander step both read; a chip's number lives here once. */
enum { BOARD_IO_AW9523_INPUT_REGISTER = 0x00, BOARD_IO_AW9523_OUTPUT_REGISTER = 0x02, BOARD_IO_AW9523_DIRECTION_REGISTER = 0x04 };
/* PI4IOE5V6408 (Diodes DS40583 rev 3-5, table 2): a 1 in DIRECTION is an output, a 1 in HIGH_Z floats it, PULL_SELECT 1 is a pull-up. */
enum { BOARD_IO_PI4IOE_DIRECTION_REGISTER = 0x03, BOARD_IO_PI4IOE_OUTPUT_REGISTER = 0x05, BOARD_IO_PI4IOE_HIGH_Z_REGISTER = 0x07,
       BOARD_IO_PI4IOE_INPUT_REGISTER = 0x0F, BOARD_IO_PI4IOE_PULL_ENABLE_REGISTER = 0x0B, BOARD_IO_PI4IOE_PULL_SELECT_REGISTER = 0x0D };
/* The CH422G takes a command per I2C address: SYSTEM its mode byte (IO_OUTPUTS: IO0-IO7 drive rather than read), OUTPUT the IO0-IO7 levels, INPUT reads them. */
enum { BOARD_IO_CH422G_SYSTEM_ADDRESS = 0x24, BOARD_IO_CH422G_OUTPUT_ADDRESS = 0x38, BOARD_IO_CH422G_INPUT_ADDRESS = 0x26,
       BOARD_IO_CH422G_IO_OUTPUTS = 0x01, BOARD_IO_CH422G_ADDRESS_COUNT = 4 };
/* The `index`th address a CH422G answers at, of BOARD_IO_CH422G_ADDRESS_COUNT; a part answering at all of them is one. */
uint8_t board_io_ch422g_address(int index);

/* @req HW-152. A register chip as the probe's expander step reads it before it switches a pin. */
typedef struct {
    const char              *name;               /* as the setup service and the probe name the chip */
    board_io_expander_kind_t kind;
    uint8_t                  pins;
    int16_t                  input_register;      /* -1: commands, no registers (CH422G) */
    uint8_t                  output_register, direction_register;
    bool                     one_is_output;       /* else a 1 in the direction register is an input */
    int16_t                  high_z_register;     /* -1: none */
    int8_t                   input_idle_level;    /* +1 high, 0 unknown, -1 as the two pull registers say */
    int16_t                  pull_enable_register, pull_select_register;   /* -1: none; a 1 in select is a pull-up */
} board_io_expander_layout_t;

/* NULL for a name no layout holds; exact, so PCA9557 is no PCA9554. */
const board_io_expander_layout_t *board_io_expander_layout_named(const char *name);
/* NULL for a kind with no layout. */
const board_io_expander_layout_t *board_io_expander_layout_of(board_io_expander_kind_t kind);

/* bytes[0] is the register, the rest its values. Nonzero is the bus's own error, passed up unchanged. `present` asks whether
 * the chip acknowledges its address, sending it no data (a register-less chip only). */
typedef struct {
    void *context;
    int (*write)(void *context, const uint8_t *bytes, size_t count);
    int (*read)(void *context, uint8_t register_index, uint8_t *value);
    int (*present)(void *context);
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

/* @req HW-161. A register-less chip (PCF8574, PCF8574A; TI SCPS068K 7.1 and 7.3.1, SCPS069H alike): the one byte written is the whole
 * port, a 1 lets a pin go to its weak pull-up (the input idiom) and a 0 drives it low, and nothing is read back, so the port
 * starts at the power-on value 0xFF (all high) whatever an earlier boot left. */
typedef struct {
    board_io_expander_wire_t wire;
    uint8_t                  port;   /* as last written */
} board_io_bare_expander_t;

/* Sends no data: the chip must only acknowledge its address (wire.present), else that error is returned. */
int board_io_bare_open(board_io_bare_expander_t *chip, board_io_expander_wire_t wire);
/* `pin` 0-7 at `level` in the port byte, then the whole byte written; RANGE for any other pin. A failed write leaves the shadow as it was. */
int board_io_bare_set(board_io_bare_expander_t *chip, int pin, bool level);
