/* @req HW-161. The register-bank, register-less and command engines against a fake chip: every I2C byte it sends for a role set, as one trace.
 * cc -Wall -Wextra -Werror -o t test_board_io_expander_map.c ../board_io_expander_map.c -I../include */
#include <stdio.h>
#include <string.h>

#include "board_io_expander_map.h"

typedef struct {
    uint8_t registers[256];
    int     fail_write_on;   /* the nth write (1-based) fails; 0 never */
    int     writes;
} fake_chip_t;

static int fake_write(void *context, const uint8_t *bytes, size_t count)
{
    fake_chip_t *chip = context;
    printf("write");
    for (size_t index = 0; index < count; index++) {
        printf(" %02x", bytes[index]);
    }
    printf("\n");
    if (++chip->writes == chip->fail_write_on) {
        return 0x107;
    }
    chip->registers[bytes[0]] = bytes[1];
    return 0;
}

static int fake_read(void *context, uint8_t register_index, uint8_t *value)
{
    fake_chip_t *chip = context;
    *value = chip->registers[register_index];
    printf("read %02x -> %02x\n", register_index, *value);
    return 0;
}

/* An AW9523B at 0x59 (AD1 GND, AD0 VBAT) as table 1 leaves it: ports at 0x0F, every pin an output, identity 0x23. */
static void aw9523_power_on(fake_chip_t *fake)
{
    memset(fake, 0, sizeof *fake);
    fake->registers[0x02] = fake->registers[0x03] = 0x0F;
    fake->registers[0x10] = 0x23;
}

/* An MCP23017 as DS20001952D table 3-3 leaves it after a reset: every pin an input (IODIR 0xFF), latches and pulls 0. */
static void mcp23017_power_on(fake_chip_t *fake)
{
    memset(fake, 0, sizeof *fake);
    fake->registers[0x00] = fake->registers[0x01] = 0xFF;
}

static void set(board_io_mapped_expander_t *chip, int pin, bool level)
{
    printf("set %d %d\n", pin, level);
    int result = board_io_mapped_set(chip, pin, level);
    if (result) {
        printf("  -> %d\n", result);
    }
}

typedef struct {
    bool absent;
    int  fail_write_on, writes;
} bare_fake_t;

static int bare_write(void *context, const uint8_t *bytes, size_t count)
{
    bare_fake_t *fake = context;
    printf("bare write %02x (%zu byte)\n", bytes[0], count);
    return ++fake->writes == fake->fail_write_on ? 0x107 : 0;
}

static int bare_present(void *context)
{
    bare_fake_t *fake = context;
    printf("bare present -> %s\n", fake->absent ? "silent" : "acknowledged");
    return fake->absent ? 0x107 : 0;
}

static void bare_set(board_io_bare_expander_t *chip, int pin, bool level)
{
    printf("bare set %d %d\n", pin, level);
    int result = board_io_bare_set(chip, pin, level);
    if (result) {
        printf("  -> %d\n", result);
    }
}

/* The CrowPanel 2.1 rotary's PCF8574 at 0x21 (TI SCPS068K 7.1, 7.3.1): no registers, one byte is the port, power-on all high. */
static void bare_cases(void)
{
    bare_fake_t fake = {0};
    board_io_bare_expander_t chip;
    board_io_expander_wire_t wire = {.context = &fake, .write = bare_write, .present = bare_present};
    printf("# PCF8574: power on, touch reset P0 low, supply P3 high, panel reset P4 low then let go, touch reset let go\n");
    int opened = board_io_bare_open(&chip, wire);
    printf("open -> %d port %02x\n", opened, chip.port);
    bare_set(&chip, 0, false);
    bare_set(&chip, 3, true);
    bare_set(&chip, 4, false);
    bare_set(&chip, 4, true);
    bare_set(&chip, 0, true);
    printf("# a pin let go and the supply switched off again\n");
    bare_set(&chip, 3, false);
    printf("port %02x\n", chip.port);
    printf("# a chip that does not answer its address: nothing written\n");
    fake = (bare_fake_t) {.absent = true};
    printf("open -> %d\n", board_io_bare_open(&chip, wire));
    printf("# a write the bus refuses leaves the port as it was\n");
    fake = (bare_fake_t) {.fail_write_on = 2};
    board_io_bare_open(&chip, wire);
    bare_set(&chip, 1, false);
    bare_set(&chip, 2, false);
    printf("port %02x\n", chip.port);
    printf("# a pin the chip does not have\n");
    bare_set(&chip, 8, true);
    bare_set(&chip, -1, true);
}

/* @req HW-161. The MCP23017 register writes for "GPA3 high, then GPB1 high" from power-on, byte for byte, against the bytes
 * the reference drivers write for the same pins (facts only): Soldered Inkplate-Arduino-library src/system/mcpExpander
 * mcpExpander.h @a2d19fc (LGPL-3.0: IODIRA 0x00, IODIRB 0x01, OLATA 0x14, OLATB 0x15, IOCON.BANK 0 kept) and
 * Adafruit-MCP23017-Arduino-Library src/Adafruit_MCP23XXX.cpp @9e67e37 (BSD: the 8-bit register number shifted left one,
 * port B ORed in). Both write the level to GPIO (0x12/0x13), which DS20001952D 3.5.10 says writes OLAT; the engine writes
 * OLAT, the same latch, before IODIR so the pin never drives the old level. */
static const uint8_t MCP23017_REFERENCE[][2] = {{0x14, 0x08}, {0x00, 0xF7}, {0x15, 0x02}, {0x01, 0xFD}};
static uint8_t s_mcp_written[8][2];
static int s_mcp_writes;

static int reference_write(void *context, const uint8_t *bytes, size_t count)
{
    (void) context;
    if (count == 2 && s_mcp_writes < 8) {
        memcpy(s_mcp_written[s_mcp_writes], bytes, 2);
    }
    s_mcp_writes++;
    return count == 2 ? 0 : 0x107;
}

static int reference_read(void *context, uint8_t register_index, uint8_t *value)
{
    (void) context;
    *value = register_index <= 0x01 ? 0xFF : 0x00;   /* power-on: IODIR 0xFF, latches 0 */
    return 0;
}

static int mcp23017_reference(const board_io_expander_map_t *map)
{
    board_io_mapped_expander_t chip;
    s_mcp_writes = 0;
    board_io_mapped_open(&chip, map, (board_io_expander_wire_t) {.write = reference_write, .read = reference_read});
    board_io_mapped_set(&chip, 3, true);
    board_io_mapped_set(&chip, 9, true);
    bool same = s_mcp_writes == 4 && !memcmp(s_mcp_written, MCP23017_REFERENCE, sizeof MCP23017_REFERENCE);
    printf("MCP23017 writes %s the reference drivers' bytes\n", same ? "equal" : "differ from");
    return same ? 0 : 6;
}

/* The e-radionica Inkplate 10 v1.0's first MCP23017 at 0x20: the e-paper lines on GPA, the battery switch on GPB1. */
static int mcp23017_cases(void)
{
    const board_io_expander_map_t *map = board_io_expander_map_of(BOARD_IO_EXPANDER_MCP23017);
    const board_io_expander_layout_t *layout = board_io_expander_layout_of(BOARD_IO_EXPANDER_MCP23017);
    if (!map || !layout || layout != board_io_expander_layout_named("MCP23017") || layout->output_register != map->output_register
        || layout->direction_register != map->direction_register || layout->pins != map->pins || layout->one_is_output != map->one_is_output) {
        return 5;
    }
    if (mcp23017_reference(map)) {
        return 6;
    }
    fake_chip_t fake;
    board_io_mapped_expander_t chip;
    board_io_expander_wire_t wire = {.context = &fake, .write = fake_write, .read = fake_read};
    printf("# MCP23017: power on, OE GPA0 low, WAKEUP GPA3 high, a GPB pin, then OE high\n");
    mcp23017_power_on(&fake);
    printf("open -> %d\n", board_io_mapped_open(&chip, map, wire));
    set(&chip, 0, false);
    set(&chip, 3, true);
    set(&chip, 9, true);
    set(&chip, 0, true);
    printf("latch %02x %02x direction %02x %02x\n", fake.registers[0x14], fake.registers[0x15], fake.registers[0x00], fake.registers[0x01]);
    printf("# a write the bus refuses leaves the cache as the chip is\n");
    mcp23017_power_on(&fake);
    fake.fail_write_on = 1;
    board_io_mapped_open(&chip, map, wire);
    set(&chip, 12, true);
    printf("cache output1 %02x direction1 %02x\n", chip.output[1], chip.direction[1]);
    printf("# a pin the chip does not have\n");
    set(&chip, 16, true);
    return 0;
}

static int failing_read(void *context, uint8_t register_index, uint8_t *value)
{
    fake_chip_t *chip = context;
    printf("read %02x -> %s\n", register_index, chip->writes < 0 ? "asleep" : "answered");
    if (chip->writes++ < 0) {
        return 0x107;
    }
    *value = chip->registers[register_index];
    return 0;
}

static void m5_set(board_io_mapped_expander_t *chip, int pin, bool level)
{
    printf("m5 set %d %d\n", pin, level);
    int result = board_io_m5_set(chip, pin, level);
    if (result) {
        printf("  -> %d\n", result);
    }
}

/* Both layouts read whole ports; the engine's map agrees with each. */
static int m5_layouts(void)
{
    static const board_io_expander_kind_t KINDS[] = {BOARD_IO_EXPANDER_M5IOE1, BOARD_IO_EXPANDER_M5PM1};
    for (size_t entry = 0; entry < 2; entry++) {
        const board_io_expander_map_t *map = board_io_expander_map_of(KINDS[entry]);
        const board_io_expander_layout_t *layout = board_io_expander_layout_of(KINDS[entry]);
        if (!map || !layout || layout->pins % 8 || layout->pins != map->pins || layout->output_register != map->output_register
            || layout->direction_register != map->direction_register || !map->one_is_output || !layout->one_is_output) {
            return 5;
        }
    }
    return 0;
}

/* M5IOE1 manual V1.4 table 3 and M5PM1 manual table 3: power-on registers; the M5PM1 reads id 0x50, every pin open-drain. */
static void m5_cases(void)
{
    fake_chip_t fake;
    board_io_mapped_expander_t chip;
    board_io_expander_wire_t wire = {.context = &fake, .write = fake_write, .read = fake_read};
    const board_io_expander_map_t *ioe = board_io_expander_map_of(BOARD_IO_EXPANDER_M5IOE1);
    const board_io_expander_map_t *pm1 = board_io_expander_map_of(BOARD_IO_EXPANDER_M5PM1);
    printf("# M5IOE1 addresses: 0x4F, then the strap range\n");
    for (int index = 0; index < 10; index++) {
        printf("%02x%s", board_io_m5ioe1_address(index), index < 9 ? " " : "\n");
    }
    printf("# PaperMono M5IOE1 at power-on: panel supply IO3 high, panel reset IO5 pulsed, touch supply IO13 high\n");
    memset(&fake, 0, sizeof fake);
    fake.registers[0x13] = 0xFF;
    fake.registers[0x14] = 0x3F;
    printf("open -> %d\n", board_io_m5_open(&chip, ioe, wire));
    m5_set(&chip, 2, true);
    m5_set(&chip, 4, false);
    m5_set(&chip, 4, true);
    m5_set(&chip, 12, true);
    printf("drive %02x %02x mode %02x %02x out %02x %02x\n", fake.registers[0x13], fake.registers[0x14], fake.registers[0x03],
           fake.registers[0x04], fake.registers[0x05], fake.registers[0x06]);
    printf("# pins the M5IOE1 does not have\n");
    m5_set(&chip, 14, true);
    m5_set(&chip, -1, true);
    printf("# a part whose reserved bits read set is no M5IOE1: refused, nothing written\n");
    memset(&fake, 0, sizeof fake);
    fake.registers[0x06] = 0x80;
    printf("open -> %d\n", board_io_m5_open(&chip, ioe, wire));
    printf("# PaperDIY M5PM1 at power-on: panel supply PYG2 high, push-pull, its function plain GPIO\n");
    memset(&fake, 0, sizeof fake);
    fake.registers[0x00] = 0x50;
    fake.registers[0x13] = 0x1F;
    fake.registers[0x16] = 0x30;
    printf("open -> %d\n", board_io_m5_open(&chip, pm1, wire));
    m5_set(&chip, 2, true);
    m5_set(&chip, 2, true);
    printf("function %02x drive %02x mode %02x out %02x\n", fake.registers[0x16], fake.registers[0x13], fake.registers[0x10], fake.registers[0x11]);
    m5_set(&chip, 5, true);
    printf("# an M5PM1 in I2C idle sleep spends the first read waking\n");
    memset(&fake, 0, sizeof fake);
    fake.registers[0x00] = 0x50;
    fake.writes = -1;
    wire.read = failing_read;
    printf("open -> %d\n", board_io_m5_open(&chip, pm1, wire));
    wire.read = fake_read;
    printf("# another chip at 0x6E: refused\n");
    memset(&fake, 0, sizeof fake);
    fake.registers[0x00] = 0x51;
    printf("open -> %d\n", board_io_m5_open(&chip, pm1, wire));
    printf("# a write the bus refuses leaves the pin to be prepared again\n");
    memset(&fake, 0, sizeof fake);
    fake.registers[0x00] = 0x50;
    fake.registers[0x13] = 0x1F;
    board_io_m5_open(&chip, pm1, wire);
    fake.fail_write_on = 4;   /* after open's I2C_CFG write: the DRIVE write */
    m5_set(&chip, 1, true);
    m5_set(&chip, 1, true);
    printf("drive %02x\n", fake.registers[0x13]);
}

/* @req HW-161. The registers M5Stack's own bring-up leaves, against ours from the same power-on values (facts only):
 * M5GFX src/board_detect/m5/pmic_ops.hpp @504242a (MIT) papermono_power_on (M5IOE1 0x4F: MODE |= 0x34/0x30, OUT |= 0x04/0x30,
 * DRIVE &= ~0x34, resets IO5/IO6 pulsed) and paperdiy_power_on (M5PM1 0x6E: FUNC &= ~0x30, MODE |= 0x04, DRIVE &= ~0x04,
 * OUT |= 0x04, I2C_CFG 0x09 = 0); M5Unified src/utility/M5IOE1_Class.inl and power/M5PM1_Class.inl @fb20bf9 (MIT) begin():
 * I2C_CFG (0x23, 0x09) = 0, idle sleep off. Only the bits of the lines driven are compared. */
static void m5_reference_cases(void)
{
    fake_chip_t fake;
    board_io_mapped_expander_t chip;
    board_io_expander_wire_t wire = {.context = &fake, .write = fake_write, .read = fake_read};
    memset(&fake, 0, sizeof fake);
    fake.registers[0x13] = 0xFF;
    fake.registers[0x14] = 0x3F;
    fake.registers[0x23] = 0x10;
    board_io_m5_open(&chip, board_io_expander_map_of(BOARD_IO_EXPANDER_M5IOE1), wire);
    static const int PAPERMONO[][2] = {{2, 1}, {4, 0}, {5, 0}, {4, 1}, {5, 1}, {12, 1}, {13, 1}};
    for (size_t step = 0; step < sizeof PAPERMONO / sizeof PAPERMONO[0]; step++) {
        board_io_m5_set(&chip, PAPERMONO[step][0], PAPERMONO[step][1]);
    }
    const uint8_t *ioe = fake.registers;
    bool same = (ioe[0x03] & 0x34) == 0x34 && (ioe[0x04] & 0x30) == 0x30 && (ioe[0x05] & 0x34) == 0x34 && (ioe[0x06] & 0x30) == 0x30
                && !(ioe[0x13] & 0x34) && !(ioe[0x14] & 0x30) && ioe[0x23] == 0x00;
    printf("reference PaperMono M5IOE1: %s\n", same ? "same as M5GFX and M5Unified" : "differs");
    memset(&fake, 0, sizeof fake);
    fake.registers[0x00] = 0x50;
    fake.registers[0x13] = 0x1F;
    fake.registers[0x16] = 0x30;
    fake.registers[0x09] = 0x01;
    board_io_m5_open(&chip, board_io_expander_map_of(BOARD_IO_EXPANDER_M5PM1), wire);
    board_io_m5_set(&chip, 2, true);
    const uint8_t *pm1 = fake.registers;
    same = !(pm1[0x16] & 0x30) && (pm1[0x10] & 0x04) && !(pm1[0x13] & 0x04) && (pm1[0x11] & 0x04) && pm1[0x09] == 0x00;
    printf("reference PaperDIY M5PM1: %s\n", same ? "same as M5GFX and M5Unified" : "differs");
}

static void helper_set(board_io_helper_expander_t *chip, int line, bool level)
{
    printf("helper set %d %d\n", line, level);
    int result = board_io_helper_set(chip, line, level);
    if (result) {
        printf("  -> %d\n", result);
    }
}

static void helper_dim(board_io_helper_expander_t *chip, int level)
{
    printf("helper dim %d\n", level);
    int result = board_io_helper_dim(chip, level);
    if (result) {
        printf("  -> %d\n", result);
    }
}

/* The CrowPanel Advance 7.0's STC8H1K28 at 0x30 as board_io_expander_lines_start() drives it: backlight dark, touch reset pulsed, then
 * lit, dimmed and darkened by the sheet. Each write is one command byte. */
static void helper_cases(void)
{
    bare_fake_t fake = {0};
    board_io_helper_expander_t chip;
    board_io_expander_wire_t wire = {.context = &fake, .write = bare_write, .present = bare_present};
    for (board_io_expander_kind_t kind = BOARD_IO_EXPANDER_STC8H1K28_V12; kind <= BOARD_IO_EXPANDER_STC8H1K28_V13; kind++) {
        const board_io_helper_commands_t *commands = board_io_helper_commands_of(kind);
        printf("# %s: dark, touch reset held then released, lit, level 50, dark, lit again at 50, level 1\n",
               kind == BOARD_IO_EXPANDER_STC8H1K28_V12 ? "STC8H1K28 V1.2" : "STC8H1K28 V1.3");
        fake = (bare_fake_t) {0};
        printf("open -> %d\n", board_io_helper_open(&chip, commands, wire));
        helper_set(&chip, BOARD_IO_HELPER_BACKLIGHT_LINE, false);
        helper_set(&chip, BOARD_IO_HELPER_TOUCH_LINE, false);
        helper_set(&chip, BOARD_IO_HELPER_TOUCH_LINE, true);
        helper_set(&chip, BOARD_IO_HELPER_BACKLIGHT_LINE, true);
        helper_dim(&chip, 50);
        helper_set(&chip, BOARD_IO_HELPER_BACKLIGHT_LINE, false);
        helper_set(&chip, BOARD_IO_HELPER_BACKLIGHT_LINE, true);
        helper_dim(&chip, 1);
        printf("bytes");
        for (int level = 0; level <= 100; level += 10) {
            printf(" %d:%02x", level, board_io_helper_byte(commands, level));
        }
        printf(" 99:%02x 100:%02x 101:%02x\n", board_io_helper_byte(commands, 99), board_io_helper_byte(commands, 100),
               board_io_helper_byte(commands, 101));
    }
    const board_io_helper_commands_t *commands = board_io_helper_commands_of(BOARD_IO_EXPANDER_STC8H1K28_V12);
    printf("helper pcf8574 %s\n", board_io_helper_commands_of(BOARD_IO_EXPANDER_PCF8574) ? "found" : "none");
    printf("# a helper that does not answer its address: nothing written\n");
    fake = (bare_fake_t) {.absent = true};
    printf("open -> %d\n", board_io_helper_open(&chip, commands, wire));
    printf("# a refused full byte from dark sends no step and leaves the light dark; the next try sends both\n");
    fake = (bare_fake_t) {.fail_write_on = 1};
    board_io_helper_open(&chip, commands, wire);
    helper_dim(&chip, 30);
    printf("lit %d level %d\n", chip.lit, chip.level);
    helper_dim(&chip, 30);
    printf("lit %d level %d\n", chip.lit, chip.level);
    printf("# a refused dark byte leaves the light lit\n");
    fake = (bare_fake_t) {.fail_write_on = 1};
    helper_dim(&chip, 0);
    printf("lit %d level %d\n", chip.lit, chip.level);
    printf("# a line the helper does not have\n");
    helper_set(&chip, 2, true);
    helper_set(&chip, -1, true);
}

int main(void)
{
    const board_io_expander_map_t *map = board_io_expander_map_of(BOARD_IO_EXPANDER_AW9523);
    printf("map %s\n", map ? "aw9523" : "none");
    printf("map tca9554 %s\n", board_io_expander_map_of(BOARD_IO_EXPANDER_TCA9554) ? "found" : "none");
    if (!map) {
        return 1;
    }
    /* The probe's layout and the engine's map are one chip: their registers must not part. */
    const board_io_expander_layout_t *layout = board_io_expander_layout_of(BOARD_IO_EXPANDER_AW9523);
    if (!layout || layout->output_register != map->output_register || layout->direction_register != map->direction_register
        || layout->pins != map->pins || layout->one_is_output != map->one_is_output || layout != board_io_expander_layout_named("AW9523")) {
        return 3;
    }
    if (board_io_expander_layout_named("PCA9557") || board_io_expander_layout_named(NULL)) {
        return 4;
    }
    fake_chip_t fake;
    board_io_mapped_expander_t chip;

    printf("# AD35-S3: backlight off on P1_0 (active low), reset P1_6 pulsed, then a port 0 pin\n");
    aw9523_power_on(&fake);
    board_io_expander_wire_t wire = {.context = &fake, .write = fake_write, .read = fake_read};
    printf("open -> %d\n", board_io_mapped_open(&chip, map, wire));
    set(&chip, 8, true);
    set(&chip, 14, false);
    set(&chip, 14, true);
    set(&chip, 5, true);
    set(&chip, 6, false);

    printf("# a pin another firmware left as an input is made an output after its level is written\n");
    aw9523_power_on(&fake);
    fake.registers[0x04] = 0xFF;
    board_io_mapped_open(&chip, map, wire);
    set(&chip, 3, false);

    printf("# another chip at the address: refused, nothing written\n");
    aw9523_power_on(&fake);
    fake.registers[0x10] = 0x00;
    int result = board_io_mapped_open(&chip, map, wire);
    printf("open -> %d (read %02x)\n", result, chip.identity_read);

    printf("# a write the bus refuses leaves the cache as the chip is\n");
    aw9523_power_on(&fake);
    fake.fail_write_on = 2;
    board_io_mapped_open(&chip, map, wire);
    set(&chip, 8, false);
    set(&chip, 9, false);
    printf("cache output1 %02x\n", chip.output[1]);

    printf("# a pin the chip does not have\n");
    set(&chip, 16, true);
    set(&chip, -1, true);
    bare_cases();
    int mcp23017 = mcp23017_cases();
    if (mcp23017 || m5_layouts()) {
        return mcp23017 ? mcp23017 : 5;
    }
    m5_cases();
    m5_reference_cases();
    helper_cases();
    return 0;
}
