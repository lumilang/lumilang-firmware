/* @req HW-180 */
#include "board_io_backlight.h"

bool board_io_backlight_rate_ok(int rate)
{
    return rate >= BOARD_IO_BACKLIGHT_RATE_MIN && rate <= BOARD_IO_BACKLIGHT_RATE_MAX;
}

uint32_t board_io_backlight_duty(int level, bool active_low)
{
    const uint32_t full = 1u << BOARD_IO_BACKLIGHT_BITS;
    const uint32_t steps = BOARD_IO_BACKLIGHT_LEVEL_MAX - BOARD_IO_BACKLIGHT_LEVEL_MIN;
    uint32_t lit = 0;
    if (level >= BOARD_IO_BACKLIGHT_LEVEL_MIN) {
        uint32_t above_floor = (uint32_t) (level > BOARD_IO_BACKLIGHT_LEVEL_MAX ? BOARD_IO_BACKLIGHT_LEVEL_MAX : level) - BOARD_IO_BACKLIGHT_LEVEL_MIN;
        lit = full * (BOARD_IO_BACKLIGHT_FLOOR_PERCENT * steps + (100 - BOARD_IO_BACKLIGHT_FLOOR_PERCENT) * above_floor) / (100 * steps);
    }
    return active_low ? full - lit : lit;
}
