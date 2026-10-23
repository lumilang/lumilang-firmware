/* @req HW-83 @req HW-67 @req HW-183. Every form board_io_power_parse(), board_io_expander_holds_parse() and
 * board_io_sense_parse() take and refuse.
 * cc -Wall -Wextra -Werror -o test_board_io_power test_board_io_power.c ../board_io_power.c -I../include */
#include "board_io_power.h"

#include <stdio.h>

static int failures;

static void expect(const char *text, int count, const int *pins, const int *levels)
{
    int got_pins[BOARD_IO_POWER_MAX], got_levels[BOARD_IO_POWER_MAX];
    int got = board_io_power_parse(text, got_pins, got_levels);
    int same = got == count;
    for (int pair = 0; same && pair < count; pair++) {
        same = got_pins[pair] == pins[pair] && got_levels[pair] == levels[pair];
    }
    if (!same) {
        failures++;
        printf("FAIL \"%s\": got %d, wanted %d\n", text ? text : "(null)", got, count);
    }
}

static void expect_holds(const char *text, int count, const board_io_expander_hold_t *want)
{
    board_io_expander_hold_t got[BOARD_IO_HOLD_MAX];
    int parsed = board_io_expander_holds_parse(text, got);
    int same = parsed == count;
    for (int hold = 0; same && hold < count; hold++) {
        same = got[hold].address == want[hold].address && got[hold].pin == want[hold].pin
               && got[hold].level == want[hold].level;
    }
    if (!same) {
        failures++;
        printf("FAIL holds \"%s\": got %d, wanted %d\n", text ? text : "(null)", parsed, count);
    }
}

static void holds(void)
{
    expect_holds("", 0, NULL);
    expect_holds("0x44:0:1", 1, (board_io_expander_hold_t[]) {{0x44, 0, 1}});
    expect_holds("0X44:15:0,0x43:3:1", 2, (board_io_expander_hold_t[]) {{0x44, 15, 0}, {0x43, 3, 1}});
    expect_holds("0x08:0:1,0x77:1:0,0x20:2:1,0x20:3:0", 4,
                 (board_io_expander_hold_t[]) {{0x08, 0, 1}, {0x77, 1, 0}, {0x20, 2, 1}, {0x20, 3, 0}});
    static const char *const REFUSED[] = {
        NULL, "0x44", "0x44:0", "0x44:0:", "0x44:0:2", "44:0:1", "0x4:0:1", "0x444:0:1", "0x07:0:1", "0x78:0:1",
        "0x44:16:1", "0x44:00:1", "0x44:0:1,", ",0x44:0:1", "0x44:0:1,0x44:0:0", "0xg4:0:1", "0x44:0:1 ",
        "0x44:0:1,0x44:1:1,0x44:2:1,0x44:3:1,0x44:4:1", "0x", "0",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect_holds(REFUSED[index], -1, NULL);
    }
}

/* @req HW-183. `forms` is the three facts' forms as letters: n none, p pin (at `pin`, `level`), c current sign. */
static void expect_sense(const char *text, int count, const char *forms, int pin, int level)
{
    board_io_sense_t facts[BOARD_IO_SENSE_FACTS];
    int got = board_io_sense_parse(text, facts);
    int same = got == count;
    for (int fact = 0; same && count >= 0 && fact < BOARD_IO_SENSE_FACTS; fact++) {
        int form = forms[fact] == 'p' ? BOARD_IO_SENSE_PIN : forms[fact] == 'c' ? BOARD_IO_SENSE_CURRENT_SIGN : BOARD_IO_SENSE_NONE;
        same = facts[fact].form == (board_io_sense_form_t) form && (form != BOARD_IO_SENSE_PIN || (facts[fact].pin == pin && facts[fact].level == level));
    }
    if (!same) {
        failures++;
        printf("FAIL sense \"%s\": got %d, wanted %d %s\n", text ? text : "(null)", got, count, forms);
    }
}

static void senses(void)
{
    expect_sense("", 0, "nnn", 0, 0);
    expect_sense("current_sign,current_sign", 2, "ccn", 0, 0);
    expect_sense("-,-,12:0", 3, "nnp", 12, 0);
    expect_sense("48:1", 1, "pnn", 48, 1);
    expect_sense("0:0,current_sign,-", 3, "pcn", 0, 0);
    static const char *const REFUSED[] = {
        NULL, "-", "-,-,-", "current", "current_sign ", "CURRENT_SIGN", "12", "12:2", "49:1", "012:1", "12:1,", ",12:1",
        "-,-,-,12:1", "12:1,,13:0", "12:1;13:0", "current_sign,current_sign,current_sign,", "123:1",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect_sense(REFUSED[index], -1, "", 0, 0);
    }
}

int main(void)
{
    holds();
    senses();
    expect("", 0, NULL, NULL);
    expect("15:1", 1, (int[]) {15}, (int[]) {1});
    expect("0:0", 1, (int[]) {0}, (int[]) {0});
    expect("48:1", 1, (int[]) {48}, (int[]) {1});
    expect("15:1,16:0", 2, (int[]) {15, 16}, (int[]) {1, 0});
    expect("48:1,47:0,46:1,45:0", 4, (int[]) {48, 47, 46, 45}, (int[]) {1, 0, 1, 0});
    static const char *const REFUSED[] = {
        NULL, "15", "15:", "15:2", "15:1,", ",15:1", "15:1,,16:0", "15:1,15:0", "49:1", "100:1", "015:1",
        "-1:1", "15:1 ", " 15:1", "15=1", "15:10", "15:1;16:0", "a:1", "1:1,2:1,3:1,4:1,5:1", "15:01",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect(REFUSED[index], -1, NULL, NULL);
    }
    printf("%s\n", failures ? "board_io_power: FAILED" : "board_io_power: ok");
    return failures != 0;
}
