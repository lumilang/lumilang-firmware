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
/* MCP23017 (Microchip DS20001952D tables 3-1, 3-3) with IOCON.BANK 0, its power-on value: IODIR (a 1 is an input, 0xFF at power-on),
 * GPPU (a 1 is a pull-up), GPIO (the pins) and OLAT (the latch); each B register sits one above its A register. */
enum { BOARD_IO_MCP23017_DIRECTION_REGISTER = 0x00, BOARD_IO_MCP23017_PULL_UP_REGISTER = 0x0C, BOARD_IO_MCP23017_INPUT_REGISTER = 0x12,
       BOARD_IO_MCP23017_OUTPUT_REGISTER = 0x14 };
/* PI4IOE5V6408 (Diodes DS40583 rev 3-5, table 2): a 1 in DIRECTION is an output, a 1 in HIGH_Z floats it, PULL_SELECT 1 is a pull-up. */
enum { BOARD_IO_PI4IOE_DIRECTION_REGISTER = 0x03, BOARD_IO_PI4IOE_OUTPUT_REGISTER = 0x05, BOARD_IO_PI4IOE_HIGH_Z_REGISTER = 0x07,
       BOARD_IO_PI4IOE_INPUT_REGISTER = 0x0F, BOARD_IO_PI4IOE_PULL_ENABLE_REGISTER = 0x0B, BOARD_IO_PI4IOE_PULL_SELECT_REGISTER = 0x0D };
/* Waveshare's CH32V003 firmware (waveshare/custom_io_expander_ch32v003 2.0.0, Apache-2.0, lines 23-31): a 1 in DIRECTION is an output;
 * it powers on with every line an output at low, and no vendor code reads DIRECTION or OUTPUT back. */
enum { BOARD_IO_CH32V003_DIRECTION_REGISTER = 0x02, BOARD_IO_CH32V003_OUTPUT_REGISTER = 0x03, BOARD_IO_CH32V003_INPUT_REGISTER = 0x04 };
/* M5IOE1 chip user manual V1.4 table 3 and IV.2: MODE 1 is an output, DRIVE 1 (the power-on value) is open-drain; port 1 holds IO9-IO14. */
enum { BOARD_IO_M5IOE1_DIRECTION_REGISTER = 0x03, BOARD_IO_M5IOE1_OUTPUT_REGISTER = 0x05, BOARD_IO_M5IOE1_INPUT_REGISTER = 0x07,
       BOARD_IO_M5IOE1_DRIVE_REGISTER = 0x13, BOARD_IO_M5IOE1_I2C_CONFIG_REGISTER = 0x23, BOARD_IO_M5IOE1_PINS = 14, BOARD_IO_M5IOE1_ADDRESS = 0x4F,
       BOARD_IO_M5IOE1_STRAP_FIRST = 0x6F, BOARD_IO_M5IOE1_STRAP_LAST = 0x76 };
/* M5PM1 chip user manual table 3 and IV.2: Device_ID 0x00 reads 0x50; MODE 1 is an output, DRIVE 1 (power-on) open-drain; FUNCTION
 * holds two bits a pin, 00 the plain GPIO its MODE and OUTPUT govern, four pins a register. */
enum { BOARD_IO_M5PM1_IDENTITY_REGISTER = 0x00, BOARD_IO_M5PM1_IDENTITY = 0x50, BOARD_IO_M5PM1_DIRECTION_REGISTER = 0x10,
       BOARD_IO_M5PM1_OUTPUT_REGISTER = 0x11, BOARD_IO_M5PM1_INPUT_REGISTER = 0x12, BOARD_IO_M5PM1_DRIVE_REGISTER = 0x13,
       BOARD_IO_M5PM1_FUNCTION_REGISTER = 0x16, BOARD_IO_M5PM1_I2C_CONFIG_REGISTER = 0x09, BOARD_IO_M5PM1_PINS = 5, BOARD_IO_M5PM1_ADDRESS = 0x6E };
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
    uint16_t                       pins_prepared;             /* M5 chips: pins already switched to a push-pull GPIO */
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

#if BOARD_IO_M5_EXPANDERS
/* @req HW-161. The `index`th address an M5IOE1 is looked for at: 0x4F, where M5Stack's boards keep it, then its strap range
 * 0x6F-0x76 (manual V1.4 V.5); 0 past the last. */
uint8_t board_io_m5ioe1_address(int index);
/* The M5IOE1 or M5PM1 `map` names, opened as board_io_mapped_open() opens a chip. The first read is asked twice: a chip in I2C idle
 * sleep spends the first transaction waking (M5PM1 manual IV.1 (10)); once open, I2C_CFG 0 keeps it awake, as M5Unified's
 * M5IOE1_Class and M5PM1_Class begin() do. An M5IOE1, which has no identity, is NOT_FOUND when the reserved
 * top bits of its MODE and OUTPUT high registers read set. */
int board_io_m5_open(board_io_mapped_expander_t *chip, const board_io_expander_map_t *map, board_io_expander_wire_t wire);
/* board_io_mapped_set(), then, once a pin, its FUNCTION bits to plain GPIO (M5PM1) and its DRIVE bit to push-pull, as M5Stack's
 * own code does before it drives a line: an open-drain high floats where the board has no pull-up. RANGE past the chip's pins. */
int board_io_m5_set(board_io_mapped_expander_t *chip, int pin, bool level);
#endif
#if BOARD_IO_EXPANDER_HELPER
/* @req HW-161. Elecrow's STC8H1K28 board helper (CrowPanel Advance V1.2 and later, schematics U13) takes one byte per write and has no
 * registers; it switches the MT9201 backlight enable and the GT911 reset itself. Its lines here are the two jobs, not its port pins. */
enum { BOARD_IO_HELPER_BACKLIGHT_LINE = 0, BOARD_IO_HELPER_TOUCH_LINE = 1 };

/* One command set. `steps` lists the bytes from faintest to full, or is NULL for every byte from `faintest` to `brightest`. */
typedef struct {
    board_io_expander_kind_t kind;
    uint8_t                  off, touch_on, faintest, brightest;
    const uint8_t           *steps;
    uint8_t                  step_count;
    bool                     full_first;   /* a step from dark needs the full byte first */
} board_io_helper_commands_t;

typedef struct {
    const board_io_helper_commands_t *commands;
    board_io_expander_wire_t          wire;
    int                               level;   /* 1-100, what the backlight shows when on */
    bool                              lit;
} board_io_helper_expander_t;

/* NULL for a kind that is no helper. */
const board_io_helper_commands_t *board_io_helper_commands_of(board_io_expander_kind_t kind);
/* The byte that shows `level` (0 off, 1-100 faintest to full). */
uint8_t board_io_helper_byte(const board_io_helper_commands_t *commands, int level);
/* Sends no data: the chip must only acknowledge its address (wire.present). The light is taken as dark, at full level when lit. */
int board_io_helper_open(board_io_helper_expander_t *chip, const board_io_helper_commands_t *commands, board_io_expander_wire_t wire);
/* The backlight line lit at the kept level or dark; the touch line released (high) sends the touch command, held low sends nothing, no
 * command holding the reset. RANGE for any other line. */
int board_io_helper_set(board_io_helper_expander_t *chip, int line, bool level);
/* `level` 0-100 kept and shown, 0 dark. A failed write leaves the state as it was. */
int board_io_helper_dim(board_io_helper_expander_t *chip, int level);
#endif
