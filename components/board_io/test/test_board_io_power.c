/* @req HW-83 @req HW-186 @req HW-183. Every form board_io_power_parse(), board_io_expander_holds_parse(),
 * board_io_charge_holds_parse(), board_io_holds_merge() and board_io_sense_parse() take and refuse.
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

static int holds_equal(const board_io_expander_hold_t *got, const board_io_expander_hold_t *want, int count)
{
    for (int hold = 0; hold < count; hold++) {
        if (got[hold].address != want[hold].address || got[hold].pin != want[hold].pin || got[hold].level != want[hold].level) {
            return 0;
        }
    }
    return 1;
}

static void expect_holds(const char *text, int count, const board_io_expander_hold_t *want)
{
    board_io_expander_hold_t got[BOARD_IO_HOLD_MAX];
    int parsed = board_io_expander_holds_parse(text, got);
    if (parsed != count || !holds_equal(got, want, count)) {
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

static const board_io_charge_pin_t CHARGE_PINS[] = {{"m5stack-tab5", 0x44, 5}, {"m5stack-tab5", 0x44, 7}, {"other", 0x20, 1}, {0, 0, 0}};

static void expect_charge(const char *text, const char *board, int count, const board_io_expander_hold_t *want)
{
    board_io_expander_hold_t got[BOARD_IO_HOLD_MAX];
    int parsed = board_io_charge_holds_parse(text, board, CHARGE_PINS, got);
    if (parsed != count || !holds_equal(got, want, count)) {
        failures++;
        printf("FAIL chg \"%s\" on %s: got %d, wanted %d\n", text ? text : "(null)", board ? board : "(null)", parsed, count);
    }
}

/* @req HW-186. chg= takes exhold='s form, but only a pin the board marks: never the C6's supply or the USB 5 V. */
static void charges(void)
{
    const char *tab5 = "m5stack-tab5";
    expect_charge("", tab5, 0, NULL);
    expect_charge("0x44:7:1,0x44:5:0", tab5, 2, (board_io_expander_hold_t[]) {{0x44, 7, 1}, {0x44, 5, 0}});
    expect_charge("0x44:7:0", tab5, 1, (board_io_expander_hold_t[]) {{0x44, 7, 0}});
    expect_charge("0x20:1:1", "other", 1, (board_io_expander_hold_t[]) {{0x20, 1, 1}});
    static const char *const REFUSED[] = {
        "0x44:7", "0x44:7:2", "44:7:1", "0x44:7:1,", "0x44:7:1,0x44:7:0",   /* not exhold's form; a pin twice */
        "0x44:0:1", "0x44:3:1", "0x44:4:0", "0x44:7:1,0x44:0:1", "0x44:0:1,0x44:7:1",   /* a pin no file marks, alone or beside one */
        "0x43:7:1", "0x20:1:1",   /* a marked pin number at another address; another board's pin */
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect_charge(REFUSED[index], tab5, -1, NULL);
    }
    expect_charge("0x44:7:1", "other", -1, NULL);
    expect_charge("0x44:7:1", "", -1, NULL);
    expect_charge("0x44:7:1", NULL, -1, NULL);
    expect_charge(NULL, tab5, -1, NULL);
    board_io_expander_hold_t unused[BOARD_IO_HOLD_MAX];
    if (board_io_charge_holds_parse("0x44:7:1", "m5stack-tab5", NULL, unused) != -1) {
        failures++;
        printf("FAIL chg with no table of marked pins\n");
    }
}

static void expect_merge(const board_io_expander_hold_t *plain, int plain_count, const board_io_expander_hold_t *charge,
                         int charge_count, int count, const board_io_expander_hold_t *want)
{
    board_io_expander_hold_t got[BOARD_IO_HOLD_MAX * 2];
    int merged = board_io_holds_merge(plain, plain_count, charge, charge_count, got);
    if (merged != count || !holds_equal(got, want, count)) {
        failures++;
        printf("FAIL merge of %d and %d holds: got %d, wanted %d\n", plain_count, charge_count, merged, count);
    }
}

/* @req HW-186. A Tab5 whose stored exhold= still holds P5 and P7 drives each pin once, and chg= has the last word. */
static void merges(void)
{
    const board_io_expander_hold_t old_line[] = {{0x44, 0, 1}, {0x44, 3, 1}, {0x44, 5, 0}, {0x44, 7, 1}};
    const board_io_expander_hold_t charge[] = {{0x44, 5, 0}, {0x44, 7, 1}};
    expect_merge(old_line, 4, charge, 2, 4, old_line);
    expect_merge(old_line, 2, charge, 2, 4, old_line);
    expect_merge(NULL, 0, charge, 2, 2, charge);
    expect_merge(old_line, 4, NULL, 0, 4, old_line);
    const board_io_expander_hold_t off[] = {{0x44, 0, 1}, {0x44, 7, 0}}, won[] = {{0x44, 0, 1}, {0x44, 7, 1}};
    expect_merge(off, 2, &charge[1], 1, 2, won);
    const board_io_expander_hold_t full[] = {{0x44, 0, 1}, {0x44, 1, 1}, {0x44, 2, 1}, {0x44, 3, 1}, {0x44, 5, 0}, {0x44, 7, 1}};
    expect_merge(full, 4, charge, 2, 6, full);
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
    charges();
    merges();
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
