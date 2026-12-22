/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51. Every form board_io_part_parse() takes and refuses.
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

static void test_clocks(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("ina226:touch:0x41:-:5000:1:2,rx8130:touch:0x32:-", entries);
    check(count == 2 && entries[1].chip == BOARD_IO_PART_RX8130 && entries[1].address == 0x32 && entries[1].interrupt == -1
              && board_io_part_find(entries, count, BOARD_IO_PART_RX8130) == &entries[1],
          "the Tab5's INA226 and RX8130 read whole, the clock with no values");
    count = board_io_part_parse("pcf85063:touch:0x51:8", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_PCF85063 && entries[0].address == 0x51 && entries[0].interrupt == 8,
          "the Smart 86 Box's PCF85063 reads whole, here with an interrupt");
    count = board_io_part_parse("pcf8563:touch:0x51:-", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_PCF8563, "a PCF8563 reads whole");
    static const char *const BESIDE[] = {"rx8130:touch:0x32:-", "pcf85063:touch:0x51:-", "pcf8563:touch:0x51:-"};
    for (size_t index = 0; index < sizeof BESIDE / sizeof BESIDE[0]; index++) {
        char text[BOARD_IO_PART_TEXT];
        snprintf(text, sizeof text, "ina226:touch:0x41:-:5000:1:2,%s", BESIDE[index]);
        check(board_io_part_parse(text, entries) == 2, BESIDE[index]);   /* each clock beside the power monitor */
    }
}

static void test_light_sensor(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("veml7700:touch:0x10:-", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_VEML7700 && entries[0].address == 0x10 && entries[0].interrupt == -1
              && board_io_part_find(entries, count, BOARD_IO_PART_VEML7700) == &entries[0],
          "a VEML7700 on the touch bus reads whole, with no values");
    count = board_io_part_parse("ina226:touch:0x41:-:5000:1:2,rx8130:touch:0x32:-,veml7700:touch:0x10:-", entries);
    check(count == 3 && entries[2].chip == BOARD_IO_PART_VEML7700, "a light sensor beside a power monitor and a clock");
}

static void test_motion_sensor(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("bmi270:touch:0x68:-", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_BMI270 && entries[0].address == 0x68 && entries[0].interrupt == -1,
          "a BMI270 on the touch bus reads whole, with no values");   /* @req DEV-44 */
    static const char longest[] = "ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,veml7700:touch:0x10:48,bmi270:touch:0x68:48";
    _Static_assert(sizeof longest == BOARD_IO_PART_TEXT, "the text is sized to the longest value of one chip per purpose");
    count = board_io_part_parse(longest, entries);
    check(count == 4 && entries[3].chip == BOARD_IO_PART_BMI270, "one chip of each purpose reads whole at the longest");
    count = board_io_part_parse("ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,veml7700:touch:0x10:48,lsm6ds:touch:0x6a:48", entries);
    check(count == 4 && entries[3].chip == BOARD_IO_PART_LSM6DS && entries[3].address == 0x6A && entries[3].interrupt == 48,
          "an LSM6DS3TR-C is a motion sensor that fits the longest text");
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
    count = board_io_part_parse("ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,veml7700:touch:0x10:48", entries);
    check(count == 3 && entries[1].chip == BOARD_IO_PART_PCF85063 && entries[2].interrupt == 48, "the longest value reads whole");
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
        "rx8130:touch:0x32",                   /* a clock without its interrupt field */
        "rx8130:touch:0x32:-:1",               /* a clock takes no values */
        "rx8130:touch:0x32:-:",
        "rx8130:spi:0x32:-",
        "rx8130:touch:0x78:-",
        "rx8130:touch:0x32:49",
        "rx8130x:touch:0x32:-",
        "rx813:touch:0x32:-",
        "RX8130:touch:0x32:-",
        "rx8130:touch:0x32:-,rx8130:touch:0x33:-",                       /* a clock twice */
        "rx8130:touch:0x32:-,pcf85063:touch:0x51:-",                     /* two clocks */
        "ina226:touch:0x41:-:5000:1:2,pcf8563:touch:0x51:-,rx8130:touch:0x32:-",
        "rx8130:touch:0x41:-,ina226:touch:0x41:-:5000:1:2",              /* two parts at one bus address */
        "ina226:touch:0x51:-:5000:1:2,pcf8563:touch:0X51:-",
        "veml7700:touch:0x10",                 /* a light sensor without its interrupt field */
        "veml7700:touch:0x10:-:1",             /* a light sensor takes no values */
        "veml7700:touch:0x10:-,veml7700:touch:0x11:-",                   /* two light sensors */
        "veml7700:touch:0x32:-,rx8130:touch:0x32:-",                     /* at the clock's address */
        "VEML7700:touch:0x10:-",
        "bmi270:touch:0x68:-:1",               /* a motion sensor takes no values */
        "bmi270:touch:0x68:-,bmi270:touch:0x69:-",                       /* two motion sensors */
        "bmi270:touch:0x68:-,lsm6ds:touch:0x6a:-",                       /* two motion sensors of two kinds */
        "lsm6ds:touch:0x6a:-:1",               /* takes no values */
        "lsm6ds3tr-c:touch:0x6a:-",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect_refused(REFUSED[index]);
    }
}

int main(void)
{
    test_accepted();
    test_clocks();
    test_light_sensor();
    test_motion_sensor();
    test_ranges();
    test_refused();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
