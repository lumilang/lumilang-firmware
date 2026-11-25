/* @req HW-180 @req HW-198. The path a board's light takes, the duty a backlight level means, both ways round, and the rates the board file may state.
 * cc -Wall -Wextra -Werror -o test_board_io_backlight test_board_io_backlight.c ../board_io_backlight.c -I../include
 * redcheck_brightness.py breaks each rule and expects this to turn red. */
#include "board_io_backlight.h"

#include <stdio.h>

static int failures, checks;

static void expect(int condition, const char *what, int level, long got)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL %s (level %d, got %ld)\n", what, level, got);
    }
}

static void rates(void)
{
    expect(!board_io_backlight_rate_ok(0), "0 Hz is no PWM", 0, 0);
    expect(!board_io_backlight_rate_ok(-5000), "a negative rate is refused", 0, 0);
    expect(!board_io_backlight_rate_ok(BOARD_IO_BACKLIGHT_RATE_MIN - 1), "a rate under the minimum is refused", 0, 0);
    expect(board_io_backlight_rate_ok(BOARD_IO_BACKLIGHT_RATE_MIN), "the minimum is taken", 0, 0);
    expect(board_io_backlight_rate_ok(5000), "5 kHz is taken", 0, 0);
    expect(board_io_backlight_rate_ok(BOARD_IO_BACKLIGHT_RATE_MAX), "the maximum is taken", 0, 0);
    expect(!board_io_backlight_rate_ok(BOARD_IO_BACKLIGHT_RATE_MAX + 1), "a rate over the maximum is refused", 0, 0);
}

static void active_high(void)
{
    const uint32_t full = 1u << BOARD_IO_BACKLIGHT_BITS;
    expect(board_io_backlight_duty(0, false) == 0, "off holds an active-high pin low", 0, board_io_backlight_duty(0, false));
    expect(board_io_backlight_duty(-7, false) == 0, "a level below 1 is off", -7, board_io_backlight_duty(-7, false));
    expect(board_io_backlight_duty(1, false) == full * BOARD_IO_BACKLIGHT_FLOOR_PERCENT / 100, "level 1 is the floor", 1, board_io_backlight_duty(1, false));
    expect(board_io_backlight_duty(100, false) == full, "level 100 holds the pin on", 100, board_io_backlight_duty(100, false));
    expect(board_io_backlight_duty(250, false) == full, "a level past 100 is 100", 250, board_io_backlight_duty(250, false));
    uint32_t middle = board_io_backlight_duty(50, false);
    expect(middle >= 557 && middle <= 559, "level 50 is about 54.5 % of full", 50, middle);
    uint32_t before = 0;
    for (int level = 1; level <= 100; level++) {
        uint32_t duty = board_io_backlight_duty(level, false);
        expect(duty > before || (level == 1 && duty > 0), "each level is brighter than the last", level, duty);
        before = duty;
    }
}

static void active_low(void)
{
    const uint32_t full = 1u << BOARD_IO_BACKLIGHT_BITS;
    expect(board_io_backlight_duty(0, true) == full, "off holds an active-low pin high", 0, board_io_backlight_duty(0, true));
    expect(board_io_backlight_duty(100, true) == 0, "level 100 holds an active-low pin low", 100, board_io_backlight_duty(100, true));
    for (int level = -1; level <= 101; level++) {
        uint32_t high = board_io_backlight_duty(level, false), low = board_io_backlight_duty(level, true);
        expect(high + low == full, "the two polarities add up to full", level, high + low);
    }
}

/* The wiring the owner's rule names, one row each: a GPIO with a rate dims whatever the board; an expander line, a GPIO without a rate
 * and a missing pin do not; an emissive controller dims by command with no pin or rate at all. */
static void paths(void)
{
    typedef struct {
        const char *what;
        board_io_backlight_wiring_t wiring;
        board_io_backlight_path_t path;
    } row_t;
    static const row_t ROWS[] = {
        {"a GPIO with a rate (active high or low is the pin's, not the path's)", {BOARD_IO_PANEL_ST7701, 38, false, 5000}, BOARD_IO_BACKLIGHT_PWM},
        {"a GPIO on any chip family's controller", {BOARD_IO_PANEL_ILI9341, 3, false, 1000}, BOARD_IO_BACKLIGHT_PWM},
        {"a GPIO with no rate stated", {BOARD_IO_PANEL_ST7701, 38, false, 0}, BOARD_IO_BACKLIGHT_SWITCH},
        {"a GPIO with a rate out of range", {BOARD_IO_PANEL_ST7701, 38, false, 50}, BOARD_IO_BACKLIGHT_SWITCH},
        {"an expander's line, whatever rate is stated", {BOARD_IO_PANEL_ST7701, -1, true, 5000}, BOARD_IO_BACKLIGHT_SWITCH},
        {"an expander's line beside a pin", {BOARD_IO_PANEL_ST7701, 4, true, 5000}, BOARD_IO_BACKLIGHT_SWITCH},
        {"no pin and no expander", {BOARD_IO_PANEL_ST7701, -1, false, 5000}, BOARD_IO_BACKLIGHT_NONE},
        {"an unknown controller still follows its wiring", {BOARD_IO_PANEL_UNKNOWN, 9, false, 5000}, BOARD_IO_BACKLIGHT_PWM},
        {"an SH8601 with no pin and no rate", {BOARD_IO_PANEL_SH8601, -1, false, 0}, BOARD_IO_BACKLIGHT_COMMAND},
        {"a CO5300 whatever pin, expander and rate", {BOARD_IO_PANEL_CO5300, 12, true, 5000}, BOARD_IO_BACKLIGHT_COMMAND},
        {"an e-paper SSD1683 with a pin and a rate", {BOARD_IO_PANEL_SSD1683, 5, false, 5000}, BOARD_IO_BACKLIGHT_NONE},
        {"an e-paper UC8179", {BOARD_IO_PANEL_UC8179, 5, false, 0}, BOARD_IO_BACKLIGHT_NONE},
    };
    for (size_t index = 0; index < sizeof ROWS / sizeof ROWS[0]; index++) {
        board_io_backlight_path_t got = board_io_backlight_path(&ROWS[index].wiring);
        expect(got == ROWS[index].path, ROWS[index].what, (int) index, (long) got);
    }
    expect(board_io_backlight_emissive(BOARD_IO_PANEL_SH8601) && board_io_backlight_emissive(BOARD_IO_PANEL_CO5300), "both AMOLED families are emissive", 0, 0);
    expect(!board_io_backlight_emissive(BOARD_IO_PANEL_ST7701) && !board_io_backlight_emissive(BOARD_IO_PANEL_AXS15231B), "an LCD is not", 0, 0);
}

/* The 0x51 byte: 0 off, 255 at 100, never past it, and each level brighter than the last. */
static void command_value(void)
{
    expect(board_io_backlight_command_value(0) == 0, "off is brightness 0", 0, board_io_backlight_command_value(0));
    expect(board_io_backlight_command_value(100) == 255, "level 100 is brightness 255", 100, board_io_backlight_command_value(100));
    expect(board_io_backlight_command_value(999) == 255, "a level past 100 is 255", 999, board_io_backlight_command_value(999));
    expect(board_io_backlight_command_value(1) == 25, "level 1 is the 10 % floor, 25 of 255", 1, board_io_backlight_command_value(1));
    int before = 0;
    for (int level = 1; level <= 100; level++) {
        int value = board_io_backlight_command_value(level);
        expect(value > before, "each level is brighter than the last", level, value);
        before = value;
    }
}

int main(void)
{
    rates();
    paths();
    command_value();
    active_high();
    active_low();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
