/* @req HW-180. The duty a backlight level means, both ways round, and the rates the board file may state.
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

int main(void)
{
    rates();
    active_high();
    active_low();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
