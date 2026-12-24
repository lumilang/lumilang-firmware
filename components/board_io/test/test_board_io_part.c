/* @req HW-172 @req PWR-8 @req DEV-43 @req DEV-51 @req DEV-67 @req HW-237 @req HW-260. Every form board_io_part_parse() takes and refuses.
 * cc -Wall -Wextra -Werror -o test_board_io_part test_board_io_part.c ../board_io_part.c -I../include */
#include "board_io_part.h"

#include <stdio.h>
#include <string.h>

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
    check(count == 1 && entries[0].chip == BOARD_IO_PART_INA226 && entries[0].address == 0x41
              && entries[0].pins[BOARD_IO_PART_INTERRUPT] == -1 && entries[0].values[BOARD_IO_INA226_SHUNT_RESISTANCE] == 5000
              && entries[0].values[BOARD_IO_INA226_ORIENTATION] == 1 && entries[0].values[BOARD_IO_INA226_CELLS] == 2,
          "the Tab5's INA226 reads whole");
    check(board_io_part_find(entries, count, BOARD_IO_PART_INA226) == &entries[0], "and is found by its chip");
}

static void test_clocks(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("ina226:touch:0x41:-:5000:1:2,rx8130:touch:0x32:-", entries);
    check(count == 2 && entries[1].chip == BOARD_IO_PART_RX8130 && entries[1].address == 0x32 && entries[1].pins[BOARD_IO_PART_INTERRUPT] == -1
              && board_io_part_find(entries, count, BOARD_IO_PART_RX8130) == &entries[1],
          "the Tab5's INA226 and RX8130 read whole, the clock with no values");
    count = board_io_part_parse("pcf85063:touch:0x51:8", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_PCF85063 && entries[0].address == 0x51 && entries[0].pins[BOARD_IO_PART_INTERRUPT] == 8,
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
    check(count == 1 && entries[0].chip == BOARD_IO_PART_VEML7700 && entries[0].address == 0x10 && entries[0].pins[BOARD_IO_PART_INTERRUPT] == -1
              && board_io_part_find(entries, count, BOARD_IO_PART_VEML7700) == &entries[0],
          "a VEML7700 on the touch bus reads whole, with no values");
    count = board_io_part_parse("ina226:touch:0x41:-:5000:1:2,rx8130:touch:0x32:-,veml7700:touch:0x10:-", entries);
    check(count == 3 && entries[2].chip == BOARD_IO_PART_VEML7700, "a light sensor beside a power monitor and a clock");
}

static void test_motion_sensor(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("bmi270:touch:0x68:-", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_BMI270 && entries[0].address == 0x68 && entries[0].pins[BOARD_IO_PART_INTERRUPT] == -1,
          "a BMI270 on the touch bus reads whole, with no values");   /* @req DEV-44 */
    static const char longest[] = "ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,aht20:touch:0x38:48:48:1,icm42670:touch:0x68:48";
    _Static_assert(sizeof longest == BOARD_IO_PART_TEXT, "the text is sized to the longest value of four purposes");
    count = board_io_part_parse(longest, entries);
    check(count == 4 && entries[3].chip == BOARD_IO_PART_ICM42670, "one chip of four purposes reads whole at the longest");
    count = board_io_part_parse("ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,veml7700:touch:0x10:48,lsm6ds:touch:0x6a:48", entries);
    check(count == 4 && entries[3].chip == BOARD_IO_PART_LSM6DS && entries[3].address == 0x6A && entries[3].pins[BOARD_IO_PART_INTERRUPT] == 48,
          "an LSM6DS3TR-C is a motion sensor that fits the longest text");
    count = board_io_part_parse("kxtj3:touch:0x0e:0,pcf85063:touch:0x51:-", entries);
    check(count == 2 && entries[0].chip == BOARD_IO_PART_KXTJ3 && entries[0].address == 0x0E && entries[0].pins[BOARD_IO_PART_INTERRUPT] == 0,
          "a KXTJ3 beside a clock: the openpaper 7's, interrupt on GPIO 0");
    count = board_io_part_parse("bma530:touch:0x18:-", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_BMA530 && entries[0].address == 0x18, "a BMA530");
}

/* @req DEV-67: a climate sensor with its rail, on the touch pair or a bus of its own. */
static void test_climate_sensor(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("aht20:39.38:0x38:-:40:1", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_AHT20 && entries[0].pins[BOARD_IO_PART_SDA] == 39
              && entries[0].pins[BOARD_IO_PART_SCL] == 38 && entries[0].address == 0x38 && entries[0].pins[BOARD_IO_PART_RAIL] == 40
              && entries[0].values[BOARD_IO_SENSOR_RAIL_LEVEL] == 1,
          "the NM-EPD-420's AHT20 reads whole: its own bus, its rail and the level that powers it");
    count = board_io_part_parse("aht20:touch:0x38:7:-1:0,veml7700:touch:0x10:-", entries);
    check(count == 2 && entries[0].pins[BOARD_IO_PART_SDA] == -1 && entries[0].pins[BOARD_IO_PART_RAIL] == -1 && entries[1].pins[BOARD_IO_PART_SDA] == -1,
          "an AHT20 with no rail beside a light sensor on the touch pair");
    count = board_io_part_parse("aht20:39.38:0x38:-:40:1,veml7700:touch:0x38:-", entries);
    check(count == 2, "one address on two buses");
    count = board_io_part_parse("veml7700:4.5:0x10:-,aht20:6.7:0x10:-:-1:1", entries);
    check(count == 2, "one address on two pin pairs");
}

/* @req DEV-67: the AHT30 is a climate sensor like the AHT20, with the same values. */
static void test_climate_aht30(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("aht30:41.40:0x38:-:-1:1", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_AHT30 && entries[0].pins[BOARD_IO_PART_SDA] == 41 && entries[0].pins[BOARD_IO_PART_SCL] == 40
              && entries[0].pins[BOARD_IO_PART_RAIL] == -1, "the ESP32-S3-BOX-3 sensor dock's AHT30: its own bus, no rail");
    expect_refused("aht20:39.38:0x38:-:40:1,aht30:41.40:0x38:-:-1:1");   /* one climate sensor a line */
    expect_refused("aht30:41.40:0x38:-");
}

/* @req DEV-67: the SHT4x, SHTC3 and SHT3x are climate sensors too. */
static void test_climate_sht4x(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("sht4x:19.20:0x44:-:-1:1,pcf8563:touch:0x51:-", entries);
    check(count == 2 && entries[0].chip == BOARD_IO_PART_SHT4X && entries[0].pins[BOARD_IO_PART_SDA] == 19
              && entries[0].pins[BOARD_IO_PART_SCL] == 20 && entries[0].pins[BOARD_IO_PART_RAIL] == -1,
          "the reTerminal E1001's SHT40 reads whole: its own bus, no rail");
    expect_refused("aht20:touch:0x38:-:40:1,sht4x:touch:0x44:-:-1:1");   /* one climate sensor a line */
    expect_refused("sht4x:touch:0x44:-");                                 /* without its rail values */
    count = board_io_part_parse("shtc3:47.48:0x70:-:-1:1", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_SHTC3 && entries[0].address == 0x70, "an SHTC3 on its own pin pair");
    count = board_io_part_parse("sht3x:touch:0x44:-:-1:1,pcf8563:touch:0x51:-", entries);
    check(count == 2 && entries[0].chip == BOARD_IO_PART_SHT3X && entries[0].pins[BOARD_IO_PART_SDA] == -1, "an SHT3x on the touch pair");
    expect_refused("shtc3:touch:0x70:-:-1:1,sht3x:touch:0x44:-:-1:1");   /* two climate sensors */
}

static void test_own_bus(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("veml7700:19.20:0x10:-", entries);
    check(count == 1 && entries[0].pins[BOARD_IO_PART_SDA] == 19 && entries[0].pins[BOARD_IO_PART_SCL] == 20 && entries[0].address == 0x10,
          "a light sensor on a bus of its own pins reads whole");
    count = board_io_part_parse("veml7700:touch:0x10:-", entries);
    check(count == 1 && entries[0].pins[BOARD_IO_PART_SDA] == -1 && entries[0].pins[BOARD_IO_PART_SCL] == -1, "the touch pair has no pins of its own");
    count = board_io_part_parse("rx8130:touch:0x32:-,veml7700:0.48:0x32:-,bmi270:48.0:0x32:7", entries);
    check(count == 3 && entries[1].pins[BOARD_IO_PART_SDA] == 0 && entries[1].pins[BOARD_IO_PART_SCL] == 48 && entries[2].pins[BOARD_IO_PART_SDA] == 48 && entries[2].pins[BOARD_IO_PART_INTERRUPT] == 7,
          "one address on three different buses, the GPIOs at both ends of the range");
    count = board_io_part_parse("ina226:19.20:0x41:-:5000:1:2,pcf8563:19.20:0x51:-", entries);
    check(count == 2 && entries[1].pins[BOARD_IO_PART_SDA] == 19, "two parts share one bus of their own");
    static const char longest[] = "ina226:48.47:0x41:48:9999999:-1:8,pcf85063:48.47:0x51:48,aht20:48.47:0x38:48:48:1,icm42670:48.47:0x68:48";
    _Static_assert(sizeof longest == BOARD_IO_PART_TEXT, "a bus of its own pins is no longer than `touch`");
    check(board_io_part_parse(longest, entries) == 4, "one chip of each purpose on its own bus reads whole at the longest");
}

/* @req HW-237. The pins and addresses of boards/reference's T5 S3 Pro, epdiy v7, TRMNL X and Inkplate 10; VCOM is each panel's own. */
static void test_epd_power(void)
{
    static const struct {
        const char *text;
        board_io_part_chip_t chip;
        uint8_t address;
        int32_t values[4];
    } BOARDS[] = {
        {"tps65185:touch:0x68:-:1600:13:11:12", BOARD_IO_PART_TPS65185, 0x68, {1600, 13, 11, 12}},   /* T5 S3 Pro and epdiy v7: PCA9535 IO1_5, IO1_3, IO1_4 */
        {"tps65185:touch:0x68:-:1100:13:11:12", BOARD_IO_PART_TPS65185, 0x68, {1100, 13, 11, 12}},   /* TRMNL X: TCA9535 P1_5, P1_3, P1_4 */
        {"tps65186:touch:0x48:-:-1:3:4:5", BOARD_IO_PART_TPS65186, 0x48, {-1, 3, 4, 5}},             /* Inkplate 10: PCAL6416A P0_3, P0_4, P0_5; VCOM stored in the chip */
    };
    board_io_part_t entries[BOARD_IO_PART_MAX];
    for (size_t index = 0; index < sizeof BOARDS / sizeof BOARDS[0]; index++) {
        int count = board_io_part_parse(BOARDS[index].text, entries);
        check(count == 1 && entries[0].chip == BOARDS[index].chip && entries[0].address == BOARDS[index].address && entries[0].pins[BOARD_IO_PART_INTERRUPT] == -1
                  && !memcmp(entries[0].values, BOARDS[index].values, sizeof BOARDS[index].values),
              BOARDS[index].text);
    }
    int count = board_io_part_parse("tps65185:touch:0x68:48:5110:15:14:13,pcf8563:touch:0x51:-", entries);
    check(count == 2 && entries[0].pins[BOARD_IO_PART_INTERRUPT] == 48 && entries[0].values[BOARD_IO_EPD_POWER_VCOM_MILLIVOLTS] == 5110
              && board_io_part_find(entries, count, BOARD_IO_PART_TPS65185) == &entries[0],
          "the longest PMIC item reads whole beside the T5 S3 Pro's clock");
    count = board_io_part_parse("tps65185:touch:0x68:-:0:0:1:2", entries);
    check(count == 1 && entries[0].values[0] == 0 && entries[0].values[1] == 0, "the smallest PMIC values read whole");
}

static void test_ranges(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count;
    count = board_io_part_parse("ina226:touch:0X7a:48:9999999:-1:8", entries);
    check(count == -1, "0x7a lies past 0x77");
    count = board_io_part_parse("ina226:touch:0X0F:48:9999999:-1:8", entries);
    check(count == 1 && entries[0].address == 0x0f && entries[0].pins[BOARD_IO_PART_INTERRUPT] == 48 && entries[0].values[0] == 9999999 && entries[0].values[1] == -1
              && entries[0].values[2] == 8, "the largest values, a capital X and upper-case hex read whole");
    count = board_io_part_parse("ina226:touch:0x41:48:9999999:-1:8,pcf85063:touch:0x51:48,veml7700:touch:0x10:48", entries);
    check(count == 3 && entries[1].chip == BOARD_IO_PART_PCF85063 && entries[2].pins[BOARD_IO_PART_INTERRUPT] == 48, "the longest value reads whole");
    count = board_io_part_parse("ina226:touch:0x08:0:1:0:1", entries);
    check(count == 1 && entries[0].address == 0x08 && entries[0].pins[BOARD_IO_PART_INTERRUPT] == 0 && entries[0].values[1] == 0, "the smallest values read whole");
    check(board_io_part_find(entries, 0, BOARD_IO_PART_INA226) == NULL, "no entry finds no chip");
}

/* @req HW-237 @req HW-260 @req DEV-44 */
static void test_refused_optional_parts(void)
{
    static const char *const REFUSED[] = {
        "tps65185:touch:0x68:-:1600:13:11",    /* a PMIC without its VCOM_CTRL pin */
        "tps65185:touch:0x68:-:1600:13:11:12:1",
        "tps65185:touch:0x68:-:5120:13:11:12", /* past -5.11 V */
        "tps65185:touch:0x68:-:1605:13:11:12", /* off the 10 mV step */
        "tps65185:touch:0x68:-:-1600:13:11:12",
        "tps65185:touch:0x68:-:-2:13:11:12",   /* -1 alone keeps the stored VCOM */
        "tps65185:touch:0x68:-:-0:13:11:12",
        "tps65185:touch:0x68:-:01600:13:11:12",
        "tps65185:touch:0x68:-:1600:16:11:12", /* an expander has pins 0-15 */
        "tps65185:touch:0x68:-:1600:13:-1:12",
        "tps65185:touch:0x68:-:1600:13:11:11", /* one pin for two lines */
        "tps65185:touch:0x68:-:1600:12:11:12",
        "tps65185:touch:0x68:-:1600:11:11:12",
        "TPS65185:touch:0x68:-:1600:13:11:12",
        "tps65187:touch:0x68:-:1600:13:11:12",
        "tps65185:spi:0x68:-:1600:13:11:12",
        "tps65185:touch:0x68:-:1600:13:11:12,tps65186:touch:0x48:-:-1:3:4:5",   /* two panel supplies */
        "tps65185:touch:0x68:-:1600:13:11:12,bmi270:touch:0x68:-",       /* two parts at one bus address */
        "iqs323:touch:0x44:-:0:2:1",           /* a touch bar without its RDY pin */
        "iqs323:touch:0x44:3:0:2",             /* two channels */
        "iqs323:touch:0x44:3:0:2:1:3",
        "iqs323:touch:0x44:3:0:0:1",           /* a channel twice */
        "iqs323:touch:0x44:3:1:1:1",
        "iqs323:touch:0x44:3:0:3:1",           /* no channel 3 */
        "iqs323:touch:0x44:3:0:-1:1",
        "iqs323:touch:0x44:3:00:2:1",
        "iqs323:touch:0x44:3:0:2:1,iqs323:touch:0x58:4:0:1:2",          /* two bars */
        "bmi270:touch:0x68:-,lsm6ds:touch:0x6a:-",                       /* two motion sensors of two kinds */
        "lsm6ds:touch:0x6a:-:1",               /* takes no values */
        "lsm6ds3tr-c:touch:0x6a:-",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect_refused(REFUSED[index]);
    }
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
        "qmi8658:touch:0x68:-,icm42670:touch:0x69:-",                    /* a line has one motion sensor, whatever the chip */
        "kxtj3:touch:0x0e:-,bma530:touch:0x18:-",
        "bma530:touch:0x18:-:1",               /* takes no values */
        "bmi270:touch:0x68:-,bmi270:touch:0x69:-",                       /* two motion sensors */
        "veml7700:19:0x10:-",                  /* a bus of one pin */
        "veml7700:19.:0x10:-",
        "veml7700:.20:0x10:-",
        "veml7700:19.19:0x10:-",               /* one pin for both lines */
        "veml7700:19.49:0x10:-",
        "veml7700:019.20:0x10:-",
        "veml7700:-1.20:0x10:-",
        "veml7700:19.20.21:0x10:-",
        "veml7700:19,20:0x10:-",
        "veml7700:Touch:0x10:-",
        "veml7700:19.20:0x10:-,rx8130:19.20:0x10:-",                     /* one address twice on one bus */
        "aht20:touch:0x38:-",                  /* a climate sensor without its rail */
        "aht20:touch:0x38:-:40",
        "aht20:touch:0x38:-:49:1",
        "aht20:touch:0x38:-:-2:1",
        "aht20:touch:0x38:-:40:2",
        "aht20:touch:0x38:-:40:1:0",
        "aht20:touch:0x38:-:40:1,aht20:touch:0x39:-:-1:1",               /* two climate sensors */
        "aht20:39.38:0x38:-:40:1,veml7700:39.38:0x38:-",                 /* one address twice on one pin pair */
        "aht20:39:0x38:-:40:1",                /* half a pin pair */
        "aht20:39.39:0x38:-:40:1",
        "aht20:39.49:0x38:-:40:1",
        "aht20:039.38:0x38:-:40:1",
        "aht20:.38:0x38:-:40:1",
        "aht20:39.:0x38:-:40:1",
        "aht20:39/38.37:0x38:-:40:1",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect_refused(REFUSED[index]);
    }
}

static void test_touch_bar(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse("iqs323:touch:0x44:3:0:2:1", entries);
    check(count == 1 && entries[0].chip == BOARD_IO_PART_IQS323 && entries[0].address == 0x44 && entries[0].pins[BOARD_IO_PART_INTERRUPT] == 3
              && entries[0].values[0] == 0 && entries[0].values[1] == 2 && entries[0].values[2] == 1,
          "a touch bar with its RDY pin and its channels in key order");
    count = board_io_part_parse("bmi270:touch:0x18:-,iqs323:touch:0x44:3:2:1:0", entries);
    check(count == 2 && board_io_part_find(entries, count, BOARD_IO_PART_IQS323) == &entries[1], "a touch bar beside a motion sensor");
    const char board_file[] = "iqs323:touch:0x44:3:0:2:1", others[] = "bmi270:touch:0x18:-";
    const unsigned bar = BOARD_IO_PART_BIT(BOARD_IO_PART_IQS323);
    check(board_io_part_source(others, board_file, bar) == board_file
              && board_io_part_source(board_file, others, bar) == board_file
              && !board_io_part_source("", board_file, bar) && !board_io_part_source(others, others, bar),
          "the line's bar, else the board file's for a line naming others, else none");
}

int main(void)
{
    test_accepted();
    test_touch_bar();
    test_clocks();
    test_light_sensor();
    test_motion_sensor();
    test_climate_sensor();
    test_climate_aht30();
    test_climate_sht4x();
    test_own_bus();
    test_epd_power();
    test_ranges();
    test_refused();
    test_refused_optional_parts();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
