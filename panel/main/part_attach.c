/* @req DEV-29 @req HW-172. Which parts attach live, and the swap. A chip without a row (the INA226, read by power_sleep.c from boot,
 * and every chip added later) restarts until it gets one. */
#include "part_attach.h"

#include <stddef.h>
#include <string.h>

#include "board_io_part.h"
#include "light_sensor.h"

typedef struct {
    board_io_part_chip_t chip;
    void (*open)(const char *parts, int touch_sda, int touch_scl);   /* NULL: no driver reads it, it is only stored */
    void (*close)(void);
} part_driver_t;

static const part_driver_t DRIVERS[] = {
    {BOARD_IO_PART_VEML7700, light_sensor_open, light_sensor_close},
    {BOARD_IO_PART_RX8130, NULL, NULL},
    {BOARD_IO_PART_PCF85063, NULL, NULL},
    {BOARD_IO_PART_PCF8563, NULL, NULL},
};

typedef struct {
    board_io_part_t before[BOARD_IO_PART_MAX], after[BOARD_IO_PART_MAX];
    int before_count, after_count;
} part_change_t;

static bool change_parsed(part_change_t *change, const char *before, const char *after)
{
    change->before_count = board_io_part_parse(before, change->before);
    change->after_count = board_io_part_parse(after, change->after);
    return change->before_count >= 0 && change->after_count >= 0;
}

/* Entries are zeroed whole before they are parsed, so memcmp sees no padding. */
static bool chip_changed(const part_change_t *change, board_io_part_chip_t chip)
{
    const board_io_part_t *was = board_io_part_find(change->before, change->before_count, chip);
    const board_io_part_t *now = board_io_part_find(change->after, change->after_count, chip);
    return !was != !now || (was && memcmp(was, now, sizeof(*was)));
}

static bool chip_has_row(board_io_part_chip_t chip)
{
    for (size_t driver = 0; driver < sizeof(DRIVERS) / sizeof(DRIVERS[0]); driver++) {
        if (DRIVERS[driver].chip == chip) {
            return true;
        }
    }
    return false;
}

bool part_attach_live(const char *before, const char *after)
{
    part_change_t change;
    if (!change_parsed(&change, before, after)) {
        return false;
    }
    for (int entry = 0; entry < change.before_count + change.after_count; entry++) {
        const board_io_part_t *part = entry < change.before_count ? &change.before[entry] : &change.after[entry - change.before_count];
        if (!chip_has_row(part->chip) && chip_changed(&change, part->chip)) {
            return false;
        }
    }
    return true;
}

void part_attach_swap(const char *before, const char *after, int touch_sda, int touch_scl)
{
    part_change_t change;
    if (!change_parsed(&change, before, after)) {
        return;
    }
    for (size_t driver = 0; driver < sizeof(DRIVERS) / sizeof(DRIVERS[0]); driver++) {
        if (DRIVERS[driver].open && chip_changed(&change, DRIVERS[driver].chip)) {
            DRIVERS[driver].close();
            DRIVERS[driver].open(after, touch_sda, touch_scl);
        }
    }
}
