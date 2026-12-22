/* @req HW-237. The e-paper PMIC's power order, replayed call by call against a fake chip and expander.
 * cc -Wall -Wextra -Werror -o test_board_io_epd_power test_board_io_epd_power.c ../board_io_epd_power.c -I../include */
#include "board_io_epd_power.h"

#include <stdio.h>
#include <string.h>

static int checks, failures;

static void check(bool held, const char *what)
{
    checks++;
    failures += !held;
    if (!held) printf("FAIL %s\n", what);
}

typedef enum { EVENT_LINE, EVENT_WRITE, EVENT_READ, EVENT_WAIT } event_kind_t;
typedef struct {
    event_kind_t kind;
    int          what;   /* the line, the register, or the milliseconds */
    int          level;  /* a line's level */
    uint8_t      data[2];
    int          length;
} event_t;

#define EVENTS_MAX 1200
typedef struct {
    event_t events[EVENTS_MAX];
    int     count, waited;
    int     good_after_reads;   /* PG reads 0xFA from this read on; -1 never */
    int     good_until_enable;  /* PG falls back once ENABLE is written */
    int     refuse_line, refuse_register;   /* -1 none */
    int     reads;
    int     stuck_value;        /* PG reads this on every read when not 0 */
    bool    enabled;
} chip_t;

static event_t *record(chip_t *chip, event_kind_t kind, int what)
{
    event_t *event = &chip->events[chip->count < EVENTS_MAX ? chip->count++ : EVENTS_MAX - 1];
    memset(event, 0, sizeof *event);
    event->kind = kind;
    event->what = what;
    return event;
}

static bool fake_line(void *context, board_io_epd_power_line_t line, bool high)
{
    chip_t *chip = context;
    record(chip, EVENT_LINE, line)->level = high;
    return !(high && (int) line == chip->refuse_line);
}

static bool fake_write(void *context, uint8_t register_address, const uint8_t *data, int length)
{
    chip_t *chip = context;
    event_t *event = record(chip, EVENT_WRITE, register_address);
    event->length = length;
    memcpy(event->data, data, length < 2 ? (size_t) length : 2);
    chip->enabled |= register_address == 0x01;
    return register_address != chip->refuse_register;
}

static bool fake_read(void *context, uint8_t register_address, uint8_t *value)
{
    chip_t *chip = context;
    bool good = chip->good_after_reads >= 0 && chip->reads++ >= chip->good_after_reads && !(chip->good_until_enable && chip->enabled);
    *value = chip->stuck_value ? (uint8_t) chip->stuck_value : good ? 0xFA : 0xF8;   /* 0xF8: VNEG not yet in regulation */
    record(chip, EVENT_READ, register_address)->data[0] = *value;
    return true;
}

static void fake_wait(void *context, int milliseconds)
{
    chip_t *chip = context;
    record(chip, EVENT_WAIT, milliseconds);
    chip->waited += milliseconds;
}

static board_io_epd_power_io_t io_of(chip_t *chip)
{
    memset(chip, 0, sizeof *chip);
    chip->refuse_line = chip->refuse_register = -1;
    return (board_io_epd_power_io_t) {chip, fake_line, fake_write, fake_read, fake_wait};
}

static bool is_line(const event_t *event, board_io_epd_power_line_t line, int level)
{
    return event->kind == EVENT_LINE && event->what == (int) line && event->level == level;
}

/* The last four events are the power-down order: PWRUP low, VCOM_CTRL low, a wait, WAKEUP low. */
static bool ends_powered_down(const chip_t *chip)
{
    if (chip->count < 4) return false;
    const event_t *last = &chip->events[chip->count - 4];
    return is_line(&last[0], BOARD_IO_EPD_POWER_PWRUP, 0) && is_line(&last[1], BOARD_IO_EPD_POWER_VCOM_CTRL, 0)
        && last[2].kind == EVENT_WAIT && is_line(&last[3], BOARD_IO_EPD_POWER_WAKEUP, 0);
}

/* No register is touched before WAKEUP is high, and nothing is written before every rail read good. */
static bool order_held(const chip_t *chip)
{
    bool awake = false, good_seen = false;
    for (int index = 0; index < chip->count; index++) {
        const event_t *event = &chip->events[index];
        awake |= is_line(event, BOARD_IO_EPD_POWER_WAKEUP, 1);
        if ((event->kind == EVENT_READ || event->kind == EVENT_WRITE) && !awake) return false;
        if (event->kind == EVENT_WRITE && !good_seen) return false;
        good_seen |= event->kind == EVENT_READ && event->data[0] == 0xFA;
    }
    return true;
}

static void test_power_up(void)
{
    chip_t chip;
    board_io_epd_power_io_t io = io_of(&chip);
    check(board_io_epd_power_up(&io, 1600) == BOARD_IO_EPD_POWER_ON, "a chip whose rails come good powers up");
    const event_t *event = chip.events;
    check(chip.count == 8, "eight calls: three lines, a wait, a read, two writes and a read");
    check(is_line(&event[0], BOARD_IO_EPD_POWER_WAKEUP, 1) && is_line(&event[1], BOARD_IO_EPD_POWER_PWRUP, 1)
              && is_line(&event[2], BOARD_IO_EPD_POWER_VCOM_CTRL, 1), "WAKEUP, then PWRUP, then VCOM_CTRL rise");
    check(event[3].kind == EVENT_WAIT && event[4].kind == EVENT_READ && event[4].what == 0x0F, "then the rails' power good is read");
    check(event[5].kind == EVENT_WRITE && event[5].what == 0x01 && event[5].length == 1 && event[5].data[0] == 0x3F, "then ENABLE takes 0x3F");
    check(event[6].kind == EVENT_WRITE && event[6].what == 0x03 && event[6].length == 2 && event[6].data[0] == 160 && event[6].data[1] == 0,
          "then VCOM1 and VCOM2 take -1.6 V as 160 steps of 10 mV");
    check(event[7].kind == EVENT_READ && event[7].what == 0x0F, "and power good is read again");
    check(order_held(&chip), "no register before WAKEUP, no write before power good");
}

static void test_vcom(void)
{
    chip_t chip;
    board_io_epd_power_io_t io = io_of(&chip);
    check(board_io_epd_power_up(&io, 5110) == BOARD_IO_EPD_POWER_ON && chip.events[6].data[0] == 0xFF && chip.events[6].data[1] == 0x01,
          "-5.11 V sets all nine VCOM bits, the ninth in VCOM2 bit 0");
    bool clear = true;
    for (int millivolts = 0; millivolts <= BOARD_IO_EPD_POWER_VCOM_MAX; millivolts += 10) {
        io = io_of(&chip);
        clear &= board_io_epd_power_up(&io, millivolts) == BOARD_IO_EPD_POWER_ON && (chip.events[6].data[1] & 0xFE) == 0
                 && (chip.events[6].data[0] | chip.events[6].data[1] << 8) == millivolts / 10;
    }
    check(clear, "every VCOM from 0 to -5.11 V leaves VCOM2's ACQ, PROG and HiZ clear and encodes exactly");
    io = io_of(&chip);
    bool untouched = board_io_epd_power_up(&io, BOARD_IO_EPD_POWER_VCOM_STORED) == BOARD_IO_EPD_POWER_ON && chip.count == 7;
    for (int index = 0; index < chip.count; index++) untouched &= !(chip.events[index].kind == EVENT_WRITE && chip.events[index].what != 0x01);
    check(untouched, "a stored VCOM writes ENABLE alone, so the chip keeps its maker's VCOM");
    static const int REFUSED[] = {-10, -2, 5120, 1605, 1, -1600};
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        io = io_of(&chip);
        check(board_io_epd_power_up(&io, REFUSED[index]) == BOARD_IO_EPD_POWER_REFUSED && chip.count == 0,
              "a VCOM out of range or off the 10 mV step moves nothing");
    }
}

static void test_failures(void)
{
    chip_t chip;
    board_io_epd_power_io_t io = io_of(&chip);
    chip.good_after_reads = -1;
    check(board_io_epd_power_up(&io, 1600) == BOARD_IO_EPD_POWER_NOT_GOOD, "rails that never come good are reported");
    check(ends_powered_down(&chip), "and the panel is powered down, WAKEUP last");
    check(chip.waited >= BOARD_IO_EPD_POWER_GOOD_MILLISECONDS && chip.waited <= BOARD_IO_EPD_POWER_GOOD_MILLISECONDS + 10,
          "after waiting the whole time, and no longer");
    for (int index = 0; index < chip.count; index++) {
        check(chip.events[index].kind != EVENT_WRITE, "nothing is written to a chip whose rails are not good");
    }

    io = io_of(&chip);
    chip.good_until_enable = 1;
    check(board_io_epd_power_up(&io, 1600) == BOARD_IO_EPD_POWER_NOT_GOOD && ends_powered_down(&chip),
          "rails that fall after ENABLE are reported and powered down");

    io = io_of(&chip);
    chip.good_after_reads = 3;
    check(board_io_epd_power_up(&io, 1600) == BOARD_IO_EPD_POWER_ON && order_held(&chip), "rails good on the fourth read power up");

    static const int REGISTERS[] = {0x01, 0x03};
    for (size_t index = 0; index < 2; index++) {
        io = io_of(&chip);
        chip.refuse_register = REGISTERS[index];
        check(board_io_epd_power_up(&io, 1600) == BOARD_IO_EPD_POWER_REFUSED && ends_powered_down(&chip),
              "a refused register write is reported and powered down");
    }
    for (int line = BOARD_IO_EPD_POWER_WAKEUP; line <= BOARD_IO_EPD_POWER_VCOM_CTRL; line++) {
        io = io_of(&chip);
        chip.refuse_line = line;
        bool none_read = true;
        board_io_epd_power_result_t result = board_io_epd_power_up(&io, 1600);
        for (int index = 0; index < chip.count; index++) none_read &= chip.events[index].kind != EVENT_READ && chip.events[index].kind != EVENT_WRITE;
        check(result == BOARD_IO_EPD_POWER_REFUSED && ends_powered_down(&chip) && none_read,
              "a refused line stops the order before any register and powers down");
    }
}

static void test_power_good_bits(void)
{
    chip_t chip;
    board_io_epd_power_io_t io;
    for (int rail = 0; rail < 8; rail++) {
        if (!(0xFA & 1 << rail)) continue;
        io = io_of(&chip);
        chip.stuck_value = 0xFF & ~(1 << rail);
        check(board_io_epd_power_up(&io, 1600) == BOARD_IO_EPD_POWER_NOT_GOOD, "any one rail out of regulation keeps the panel off");
    }
    io = io_of(&chip);
    chip.stuck_value = 0xFF;
    check(board_io_epd_power_up(&io, 1600) == BOARD_IO_EPD_POWER_ON, "the two unused PG bits are ignored");
}

static void test_power_down(void)
{
    chip_t chip;
    board_io_epd_power_io_t io = io_of(&chip);
    board_io_epd_power_down(&io);
    check(chip.count == 4 && ends_powered_down(&chip), "power down drops PWRUP and VCOM_CTRL, waits, then drops WAKEUP");
}

int main(void)
{
    test_power_up();
    test_vcom();
    test_failures();
    test_power_good_bits();
    test_power_down();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
