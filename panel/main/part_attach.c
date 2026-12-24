/* @req DEV-29 @req HW-172 @req DEV-67. Which parts attach live, and the swap. A chip not named here (the INA226, read by
 * power_sleep.c from boot, and every chip added later) restarts until it is. */
#include "part_attach.h"

#include <string.h>

#include "board_io_part.h"
#include "sensor_attach.h"

/* The sensors sensor_attach.c opens, and the clocks, which are only stored. */
static const uint32_t LIVE_CHIPS = BOARD_IO_PART_BIT(BOARD_IO_PART_VEML7700) | BOARD_IO_PART_BIT(BOARD_IO_PART_AHT20) | BOARD_IO_PART_BIT(BOARD_IO_PART_AHT30) | BOARD_IO_PART_BIT(BOARD_IO_PART_SHT4X)
                                 | BOARD_IO_PART_BIT(BOARD_IO_PART_SHTC3) | BOARD_IO_PART_BIT(BOARD_IO_PART_SHT3X) | BOARD_IO_PART_BIT(BOARD_IO_PART_RX8130)
                                 | BOARD_IO_PART_BIT(BOARD_IO_PART_PCF85063) | BOARD_IO_PART_BIT(BOARD_IO_PART_PCF8563);
_Static_assert(BOARD_IO_PART_CHIPS <= 32, "LIVE_CHIPS holds one bit per chip");

/* Entries are zeroed whole before they are parsed, so memcmp sees no padding. */
uint32_t part_attach_changes(const char *before, const char *after)
{
    board_io_part_t was[BOARD_IO_PART_MAX], now[BOARD_IO_PART_MAX];
    int was_count = board_io_part_parse(before, was), now_count = board_io_part_parse(after, now);
    uint32_t changed = was_count < 0 || now_count < 0 ? UINT32_MAX : 0;
    for (int chip = 0; chip < BOARD_IO_PART_CHIPS; chip++) {
        const board_io_part_t *old_entry = board_io_part_find(was, was_count, chip), *new_entry = board_io_part_find(now, now_count, chip);
        if (!old_entry != !new_entry || (old_entry && memcmp(old_entry, new_entry, sizeof *old_entry))) {
            changed |= 1u << chip;
        }
    }
    return changed;
}

bool part_attach_live(uint32_t changes)
{
    return !(changes & ~LIVE_CHIPS);
}

void part_attach_swap(uint32_t changes, const char *parts, int touch_sda, int touch_scl)
{
    for (int chip = 0; chip < BOARD_IO_PART_CHIPS; chip++) {
        if (changes >> chip & 1) {
            sensor_attach_close(chip);
            sensor_attach_open(parts, chip, touch_sda, touch_scl);
        }
    }
}
