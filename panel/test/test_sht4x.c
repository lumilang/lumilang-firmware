/* @req DEV-67
 * The Sensirion drivers (SHT4x, SHT3x, SHTC3) against a fake bus: frame maths against values and CRCs computed apart from sht4x.h
 * (Python, each datasheet's formula in exact fractions, a bitwise CRC-8 0x31/0xFF), the commands, every refusal, the rail, a dead
 * sensor going quiet, up/env.
 *
 *     cc -Wall -Wextra -Werror -o test_sht4x test_sht4x.c ../main/sht4x.c ../main/climate.c ../components/reading/reading.c \
 *        -I../components/reading/include -I../main -I../../components/board_io/include -I../../plugin/host/shim && ./test_sht4x
 */
#include "esp_log.h"
#include "fake_sensor.h"
#include "reading_check.h"
#include "sht4x.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;   /* the shim's log gate */

/* The bus: what a read returns, what was written, whether the rail is on. */
static uint8_t s_frame[6], s_last;
static uint16_t s_commands[4];   /* the last writes, two bytes each */
static bool s_answers = true;
static int s_writes;

bool i2c_part_transfer(void *part, const uint8_t *out, size_t out_size, uint8_t *in, size_t in_size)
{
    (void) part;
    if (!s_answers || !s_rail) {
        return false;
    }
    if (out_size) {
        s_last = out[0];
        s_commands[s_writes++ % 4] = (uint16_t) (out[0] << 8 | (out_size > 1 ? out[1] : 0));
    }
    if (in_size) {
        memcpy(in, s_frame, 6);
    }
    return true;
}

static uint32_t step(void) { return SHT4X_DRIVER.step(&s_part, s_state); }

static const sensirion_scale_t SHT4X_SCALE = {65535, 12500, 600}, SHT3X_SCALE = {65535, 10000, 0}, SHTC3_SCALE = {65536, 10000, 0};

static const uint8_t FRAME_25_56[6] = {0x66, 0x66, 0x93, 0x80, 0x00, 0xa2};     /* 25.00 C, 56.50 %RH */
static const uint8_t FRAME_LOWEST[6] = {0x00, 0x00, 0x81, 0xff, 0xff, 0xac};    /* -45.00 C, 119 %RH cropped to 100.00 */
static const uint8_t FRAME_HIGHEST[6] = {0xff, 0xff, 0xac, 0x00, 0x00, 0x81};   /* 130.00 C, -6 %RH cropped to 0.00 */
static const uint8_t FRAME_COLD[6] = {0x40, 0x00, 0x08, 0x0c, 0x00, 0x35};      /* -1.2493 C rounds to -1.25 */
static const uint8_t FRAME_SHT3X[6] = {0x66, 0x66, 0x93, 0x7f, 0xff, 0x8f};     /* SHT3x: 25.00 C, 50.00 %RH */
static const uint8_t FRAME_SHTC3[6] = {0x66, 0x66, 0x93, 0x80, 0x00, 0xa2};     /* SHTC3: 25.00 C, 50.00 %RH */
static const uint8_t FRAME_EDGE[6] = {0xea, 0x62, 0xc0, 0xea, 0x61, 0x93};      /* where /65535 and /65536 round apart */

static void cycle(const uint8_t *frame, uint32_t delays[3])
{
    memcpy(s_frame, frame, 6);
    delays[0] = step();
    ok(s_rail, "the rail is on during the cycle");
    delays[1] = step();
    delays[2] = step();
}

static void test_maths(void)
{
    int16_t temperature;
    uint16_t humidity;
    ok(sensirion_decode(FRAME_25_56, &SHT4X_SCALE, &temperature, &humidity) && temperature == 2500 && humidity == 5650, "25.00 C, 56.50 %RH");
    ok(sensirion_decode(FRAME_LOWEST, &SHT4X_SCALE, &temperature, &humidity) && temperature == -4500 && humidity == 10000, "-45 C; humidity cropped to 100");
    ok(sensirion_decode(FRAME_HIGHEST, &SHT4X_SCALE, &temperature, &humidity) && temperature == 13000 && humidity == 0, "130 C; humidity cropped to 0");
    ok(sensirion_decode(FRAME_COLD, &SHT4X_SCALE, &temperature, &humidity) && temperature == -125, "a negative temperature rounds to the nearest");
    uint8_t bad[6];
    memcpy(bad, FRAME_25_56, 6);
    bad[2] ^= 1;
    ok(!sensirion_decode(bad, &SHT4X_SCALE, &temperature, &humidity), "a bad temperature CRC is refused");
    memcpy(bad, FRAME_25_56, 6);
    bad[4] ^= 1;
    ok(!sensirion_decode(bad, &SHT4X_SCALE, &temperature, &humidity), "a bad humidity CRC is refused");
}

static void test_families_maths(void)
{
    int16_t temperature;
    uint16_t humidity;
    ok(sensirion_decode(FRAME_SHT3X, &SHT3X_SCALE, &temperature, &humidity) && temperature == 2500 && humidity == 5000, "SHT3x: 25.00 C, 50.00 %RH");
    ok(sensirion_decode(FRAME_SHTC3, &SHTC3_SCALE, &temperature, &humidity) && temperature == 2500 && humidity == 5000, "SHTC3: 25.00 C, 50.00 %RH");
    ok(sensirion_decode(FRAME_EDGE, &SHT3X_SCALE, &temperature, &humidity) && temperature == 11523 && humidity == 9156, "SHT3x divides by 65535");
    ok(sensirion_decode(FRAME_EDGE, &SHTC3_SCALE, &temperature, &humidity) && temperature == 11522 && humidity == 9155, "SHTC3 divides by 65536");
    ok(sensirion_decode(FRAME_LOWEST, &SHT3X_SCALE, &temperature, &humidity) && temperature == -4500 && humidity == 10000, "SHT3x: the full word is 100 %RH");
}

/* One sample of `driver` on a fresh, zeroed state: the delays of its steps until it sleeps a minute, and how many steps that took. */
static int sample(const sensor_driver_t *driver, const uint8_t *frame, uint32_t delays[4])
{
    uint8_t state[8] = {0};
    memcpy(s_frame, frame, 6);
    s_writes = 0;
    ok(driver->open(&s_part, state), "opens");
    int steps = 0;
    do {
        delays[steps] = driver->step(&s_part, state);
    } while (delays[steps++] != 60000 && steps < 4);
    return steps;
}

static void test_sht3x_cycle(void)
{
    uint32_t delays[4];
    ok(SHT3X_DRIVER.chip == BOARD_IO_PART_SHT3X && SHTC3_DRIVER.chip == BOARD_IO_PART_SHTC3 && SHT3X_DRIVER.kinds[0] == &READING_TEMPERATURE
           && SHTC3_DRIVER.kinds[1] == &READING_HUMIDITY && SHTC3_DRIVER.state_size <= 8, "the SHT3x's and SHTC3's rows");
    ok(sample(&SHT3X_DRIVER, FRAME_SHT3X, delays) == 3 && delays[0] == 2 && delays[1] == 16, "SHT3x: power-up 2 ms, conversion 16 ms");
    ok(s_writes == 1 && s_commands[0] == 0x2400, "SHT3x: one command, 2400: single shot, high repeatability, no clock stretching");
    ok(!s_rail && !strcmp(env(), "{\"temp_c\":25.00,\"rh\":50.00}"), "SHT3x: the rail is off and up/env has its sample");
}

static void test_shtc3_cycle(void)
{
    uint32_t delays[4];
    ok(sample(&SHTC3_DRIVER, FRAME_SHTC3, delays) == 4 && delays[0] == 2 && delays[1] == 1 && delays[2] == 13,
       "SHTC3: power-up 2 ms, wake-up 1 ms, conversion 13 ms");
    ok(s_writes == 3 && s_commands[0] == 0x3517 && s_commands[1] == 0x7866 && s_commands[2] == 0xB098,
       "SHTC3: wake 3517, measure 7866 (normal mode, temperature first, no clock stretching), sleep B098");
    uint8_t bad[6];
    memcpy(bad, FRAME_SHTC3, 6);
    bad[5] ^= 1;
    ok(sample(&SHTC3_DRIVER, bad, delays) == 4 && s_writes == 3 && s_commands[2] == 0xB098, "SHTC3: a bad frame still puts it to sleep");
    s_answers = false;
    ok(sample(&SHTC3_DRIVER, FRAME_SHTC3, delays) == 2 && s_writes == 0 && !s_rail, "SHTC3: a refused wake-up is a miss, rail off");
    s_answers = true;
}

static void test_cycle(void)
{
    uint32_t delays[3];
    ok(SHT4X_DRIVER.chip == BOARD_IO_PART_SHT4X && SHT4X_DRIVER.kinds[0] == &READING_TEMPERATURE
           && SHT4X_DRIVER.kinds[1] == &READING_HUMIDITY && SHT4X_DRIVER.state_size <= sizeof s_state, "the driver's row");
    s_part.readings[0] = reading_claim(&READING_TEMPERATURE);
    s_part.readings[1] = reading_claim(&READING_HUMIDITY);
    ok(SHT4X_DRIVER.open(&s_part, s_state) && !s_rail, "opens with the rail off");
    ok(!strcmp(env(), ""), "no reading before the first sample");
    cycle(FRAME_25_56, delays);
    ok(delays[0] == 2 && delays[1] == 10 && delays[2] == 60000, "power-up 2 ms, conversion 10 ms, then a minute");
    ok(s_last == 0xFD && s_writes == 1, "one command: FD, high repeatability");
    ok(!s_rail, "the rail is off once the sample is taken");
    ok(!strcmp(env(), "{\"temp_c\":25.00,\"rh\":56.50}"), "25.00 C and 56.50 %RH: the up/env line");
}

static void test_misses(void)
{
    uint32_t delays[3];
    uint8_t bad[6];
    cycle(FRAME_COLD, delays);
    memcpy(bad, FRAME_25_56, 6);
    bad[5] ^= 1;
    cycle(bad, delays);
    ok(delays[2] == 60000 && !s_rail, "a bad CRC ends the cycle with the rail off");
    ok(strstr(env(), "-1.25") != NULL, "one miss keeps the last reading");
    cycle(bad, delays);
    ok(!strcmp(env(), "{}"), "two misses in a row drop it: a dead sensor goes quiet");
    s_answers = false;
    int writes = s_writes;
    step();
    ok(step() == 60000 && !s_rail && s_writes == writes, "a silent sensor is a miss");
    s_answers = true;
    cycle(FRAME_25_56, delays);
    ok(strstr(env(), "25.00") != NULL, "and it recovers");
}

int main(void)
{
    const uint8_t check_bytes[2] = {0xBE, 0xEF};
    ok(aht20_crc8(check_bytes, 2) == 0x92, "Sensirion's CRC example: BE EF gives 0x92");
    test_maths();
    test_cycle();
    test_misses();
    test_families_maths();
    test_sht3x_cycle();
    test_shtc3_cycle();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
