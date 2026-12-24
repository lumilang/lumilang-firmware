/* @req HW-180 @req HW-198 */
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

bool board_io_backlight_emissive(board_io_panel_kind_t kind)
{
    return kind == BOARD_IO_PANEL_SH8601 || kind == BOARD_IO_PANEL_CO5300;
}

board_io_backlight_path_t board_io_backlight_path(const board_io_backlight_wiring_t *wiring)
{
    if (board_io_backlight_emissive(wiring->kind)) {
        return BOARD_IO_BACKLIGHT_COMMAND;
    }
    if (wiring->kind == BOARD_IO_PANEL_SSD1683 || wiring->kind == BOARD_IO_PANEL_UC8179
        || (BOARD_IO_WITH_SSD1677 && wiring->kind == BOARD_IO_PANEL_SSD1677)) {
        return BOARD_IO_BACKLIGHT_NONE;
    }
    if (BOARD_IO_WITH_IT8951 && wiring->kind == BOARD_IO_PANEL_IT8951) {   /* @req HW-241: e-paper, no lamp */
        return BOARD_IO_BACKLIGHT_NONE;
    }
    if (wiring->expander) {
        return BOARD_IO_BACKLIGHT_SWITCH;
    }
    if (wiring->pin < 0) {
        return BOARD_IO_BACKLIGHT_NONE;
    }
    return board_io_backlight_rate_ok(wiring->pwm_hz) ? BOARD_IO_BACKLIGHT_PWM : BOARD_IO_BACKLIGHT_SWITCH;
}

bool board_io_backlight_dims(board_io_backlight_path_t path)
{
    return path == BOARD_IO_BACKLIGHT_PWM || path == BOARD_IO_BACKLIGHT_COMMAND;
}

uint8_t board_io_backlight_command_value(int level)
{
    uint32_t value = board_io_backlight_duty(level, false) >> (BOARD_IO_BACKLIGHT_BITS - 8);
    return (uint8_t) (value > 255 ? 255 : value);
}
