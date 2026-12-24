/* @req DEV-43. Both clock register maps against bytes written out by hand from the datasheets' tables and epoch seconds from
 * Python's datetime: a leap day, the 24 hour wrap, the PCF8563's century, every refusal, and when a synced clock is written.
 *
 *     cc -Wall -Wextra -Werror -o test_board_io_clock test_board_io_clock.c ../board_io_clock.c -I../include && ./test_board_io_clock
 */
#include <stdio.h>
#include <string.h>

#include "board_io_clock.h"

static int fails, checks;

static void check(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

typedef struct {
    int64_t seconds;
    uint8_t time[7];   /* seconds to years, as the chip holds them */
    const char *what;
} vector_t;

/* weekday: Sunday 0 */
static const vector_t PCF8563_VECTORS[] = {
    {946684800, {0x00, 0x00, 0x00, 0x01, 6, 0x01, 0x00}, "2000-01-01 00:00:00, a Saturday"},
    {1709251199, {0x59, 0x59, 0x23, 0x29, 4, 0x02, 0x24}, "2024-02-29 23:59:59, a leap day"},
    {1709251200, {0x00, 0x00, 0x00, 0x01, 5, 0x03, 0x24}, "2024-03-01 00:00:00, the 24 hour wrap past it"},
    {4102444799, {0x59, 0x59, 0x23, 0x31, 4, 0x12, 0x99}, "2099-12-31 23:59:59"},
    {4102444800, {0x00, 0x00, 0x00, 0x01, 5, 0x81, 0x00}, "2100-01-01 00:00:00, the century bit set"},
    {4107587696, {0x56, 0x34, 0x12, 0x01, 1, 0x83, 0x00}, "2100-03-01 12:34:56, 2100 no leap year"},
    {7258118399, {0x59, 0x59, 0x23, 0x31, 2, 0x92, 0x99}, "2199-12-31 23:59:59, the last second it holds"},
};

/* The chip's registers from 0: control bytes zero, then the time at its seconds register. */
static int registers_of(board_io_clock_chip_t chip, const uint8_t time[7], uint8_t registers[BOARD_IO_CLOCK_READ_MAX])
{
    int start = board_io_clock_read_size(chip) - 7;
    memset(registers, 0, BOARD_IO_CLOCK_READ_MAX);
    memcpy(registers + start, time, 7);
    return start;
}

static void check_map(board_io_clock_chip_t chip, const char *name, int vector_count)
{
    char what[160];
    for (int vector_index = 0; vector_index < vector_count; vector_index++) {
        const vector_t *vector = &PCF8563_VECTORS[vector_index];
        uint8_t time[7], registers[BOARD_IO_CLOCK_READ_MAX], written[BOARD_IO_CLOCK_WRITE_SIZE];
        memcpy(time, vector->time, 7);
        if (chip == BOARD_IO_CLOCK_PCF85063) {
            time[5] &= 0x1F;   /* no century bit */
        }
        int start = registers_of(chip, time, registers);
        int64_t seconds = -1;
        snprintf(what, sizeof what, "%s reads %s", name, vector->what);
        check(board_io_clock_decode(chip, registers, &seconds) && seconds == vector->seconds, what);
        snprintf(what, sizeof what, "%s writes %s", name, vector->what);
        check(board_io_clock_encode(chip, vector->seconds, written) && written[0] == start && !memcmp(written + 1, time, 7), what);
    }
}

static void check_refusals(board_io_clock_chip_t chip, const char *name)
{
    char what[160];
    static const struct {
        int index;
        uint8_t value;
        const char *what;
    } BAD[] = {
        {0, 0x80, "the lost-time flag"},  {0, 0x5A, "a seconds digit over 9"}, {0, 0x60, "second 60"},
        {2, 0x24, "hour 24"},              {3, 0x00, "day 0"},                  {3, 0x30, "February 30"},
        {5, 0x13, "month 13"},             {5, 0x00, "month 0"},                {6, 0xA0, "a years digit over 9"},
    };
    static const uint8_t LEAP_TIME[7] = {0x00, 0x00, 0x12, 0x29, 0, 0x02, 0x24};   /* 2024-02-29 12:00:00 */
    for (size_t bad_index = 0; bad_index < sizeof BAD / sizeof BAD[0]; bad_index++) {
        uint8_t time[7], registers[BOARD_IO_CLOCK_READ_MAX];
        int64_t seconds;
        memcpy(time, LEAP_TIME, 7);
        time[BAD[bad_index].index] = BAD[bad_index].value;
        registers_of(chip, time, registers);
        snprintf(what, sizeof what, "%s refuses %s", name, BAD[bad_index].what);
        check(!board_io_clock_decode(chip, registers, &seconds), what);
    }
    uint8_t registers[BOARD_IO_CLOCK_READ_MAX], written[BOARD_IO_CLOCK_WRITE_SIZE];
    int64_t seconds;
    registers_of(chip, LEAP_TIME, registers);
    check(board_io_clock_decode(chip, registers, &seconds), "the leap day reads");
    registers[0] = 0x20;
    snprintf(what, sizeof what, "%s refuses a stopped clock", name);
    check(!board_io_clock_decode(chip, registers, &seconds), what);
    registers[0] = 0x02;
    snprintf(what, sizeof what, "%s: 12 hour mode %s", name, chip == BOARD_IO_CLOCK_PCF85063 ? "is refused" : "is a PCF8563 bit it ignores");
    check(board_io_clock_decode(chip, registers, &seconds) == (chip == BOARD_IO_CLOCK_PCF8563), what);
    snprintf(what, sizeof what, "%s writes nothing before 2000", name);
    check(!board_io_clock_encode(chip, 946684799, written), what);
}

int main(void)
{
    check(board_io_clock_read_size(BOARD_IO_CLOCK_PCF8563) == 9 && board_io_clock_read_size(BOARD_IO_CLOCK_PCF85063) == 11,
          "a read covers registers 0-8 and 0-0x0A");
    check_map(BOARD_IO_CLOCK_PCF8563, "PCF8563", 7);
    check_map(BOARD_IO_CLOCK_PCF85063, "PCF85063A", 4);   /* it holds 2000-2099 */
    uint8_t written[BOARD_IO_CLOCK_WRITE_SIZE];
    check(!board_io_clock_encode(BOARD_IO_CLOCK_PCF85063, 4102444800, written), "the PCF85063A writes nothing in 2100");
    check(!board_io_clock_encode(BOARD_IO_CLOCK_PCF8563, 7258118400, written), "the PCF8563 writes nothing in 2200");
    check_refusals(BOARD_IO_CLOCK_PCF8563, "PCF8563");
    check_refusals(BOARD_IO_CLOCK_PCF85063, "PCF85063A");

    check(!board_io_clock_should_write(true, 1000, 1002, -1), "2 s apart is left alone");
    check(board_io_clock_should_write(true, 1000, 1003, -1), "3 s apart is written");
    check(board_io_clock_should_write(true, 1003, 1000, -1), "3 s ahead is written");
    check(board_io_clock_should_write(false, 0, 1000, -1), "a chip without a time is written");
    check(!board_io_clock_should_write(false, 0, 1000, 3599), "not twice within the hour");
    check(board_io_clock_should_write(false, 0, 1000, 3600), "again after an hour");

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
