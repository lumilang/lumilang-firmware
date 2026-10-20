/* @req HW-161. The register-bank engine against a fake chip: every I2C byte it sends for a role set, as one trace.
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

static void set(board_io_mapped_expander_t *chip, int pin, bool level)
{
    printf("set %d %d\n", pin, level);
    int result = board_io_mapped_set(chip, pin, level);
    if (result) {
        printf("  -> %d\n", result);
    }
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
    board_io_expander_wire_t wire = {&fake, fake_write, fake_read};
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
    return 0;
}
