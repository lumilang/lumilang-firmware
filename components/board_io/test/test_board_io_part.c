/* @req HW-172 @req PWR-8. Every form board_io_part_parse() takes and refuses.
 * cc -Wall -Wextra -Werror -o test_board_io_part test_board_io_part.c ../board_io_part.c -I../include */
#include "board_io_part.h"

#include <stdio.h>

static int failures, checks;

static void check(int condition, const char *what)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL %s\n", what);
    }
}

static void expect_refused(const char *text)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int got = board_io_part_parse(text, entries);
    checks++;
    if (got != -1) {
        failures++;
        printf("FAIL \"%s\": got %d entries, wanted a refusal\n", text, got);
    }
}

static void test_accepted(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    check(board_io_part_parse("", entries) == 0, "an empty value declares no part");
    check(board_io_part_parse(NULL, entries) == -1, "no value is refused");

    int count = board_io_part_parse("ina226:touch:0x41:-:5000:1:2", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_INA226 && entries[0].bus == BOARD_IO_PART_BUS_TOUCH && entries[0].address == 0x41
              && entries[0].interrupt == -1 && entries[0].values[BOARD_IO_INA226_SHUNT_RESISTANCE] == 5000
              && entries[0].values[BOARD_IO_INA226_ORIENTATION] == 1 && entries[0].values[BOARD_IO_INA226_CELLS] == 2,
          "the Tab5's INA226 reads whole");
    check(board_io_part_find(entries, count, BOARD_IO_PART_INA226) == &entries[0], "and is found by its chip");
}

static void test_ranges(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count;
    count = board_io_part_parse("ina226:touch:0X7a:48:9999999:-1:8", entries);
    check(count == -1, "0x7a lies past 0x77");
    count = board_io_part_parse("ina226:touch:0X0F:48:9999999:-1:8", entries);
    check(count == 1 && entries[0].address == 0x0f && entries[0].interrupt == 48 && entries[0].values[0] == 9999999 && entries[0].values[1] == -1
              && entries[0].values[2] == 8, "the largest values, a capital X and upper-case hex read whole");
    count = board_io_part_parse("ina226:touch:0x08:0:1:0:1", entries);
    check(count == 1 && entries[0].address == 0x08 && entries[0].interrupt == 0 && entries[0].values[1] == 0, "the smallest values read whole");
    check(board_io_part_find(entries, 0, BOARD_IO_PART_INA226) == NULL, "no entry finds no chip");
}

static void test_refused(void)
{
    static const char *const REFUSED[] = {
        "ina226:touch:0x41:-",                 /* no shunt: no driver starts (PWR-8) */
        "ina226:touch:0x41:-:5000:1",
        "ina226:touch:0x41:-:5000:1:2:9",
        "ina226:touch:0x41:-:0:1:2",
        "ina226:touch:0x41:-:10000000:1:2",
        "ina226:touch:0x41:-:05000:1:2",
        "ina226:touch:0x41:-:-5000:1:2",
        "ina226:touch:0x41:-:5000:2:2",
        "ina226:touch:0x41:-:5000:-0:2",
        "ina226:touch:0x41:-:5000:+1:2",
        "ina226:touch:0x41:-:5000:1:0",
        "ina226:touch:0x41:-:5000:1:9",
        "ina226:touch:0x41:49:5000:1:2",
        "ina226:touch:0x41:07:5000:1:2",
        "ina226:touch:0x41:-1:5000:1:2",
        "ina226:touch:0x41::5000:1:2",
        "ina226:touch:0x07:-:5000:1:2",
        "ina226:touch:0x78:-:5000:1:2",
        "ina226:touch:0x4:-:5000:1:2",
        "ina226:touch:0x041:-:5000:1:2",
        "ina226:touch:41:-:5000:1:2",
        "ina226:touch:0x4g:-:5000:1:2",
        "ina219:touch:0x41:-:5000:1:2",
        "INA226:touch:0x41:-:5000:1:2",
        "ina226:spi:0x41:-:5000:1:2",
        "ina226:touch:0x40:-:5000:1:2,ina226:touch:0x41:-:5000:1:2",   /* a chip twice */
        "ina226:touch:0x41:-:5000:1:2,",
        ",ina226:touch:0x41:-:5000:1:2",
        "ina226:touch:0x41:-:5000:1:2 ",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect_refused(REFUSED[index]);
    }
}

int main(void)
{
    test_accepted();
    test_ranges();
    test_refused();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
