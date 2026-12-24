/* @req DEV-32 @req HW-47 @req DEV-67
 * The AHT20 and AHT30 drivers and their sample cycle against a fake bus: frame maths with an independently computed CRC,
 * the AHT20's start-up register reset (datasheet V1.0.03), every refusal, the power rail off after every cycle, a dead or
 * absent sensor going quiet, and its readings in up/env.
 *
 *     cc -Wall -Wextra -Werror -o test_aht20 test_aht20.c ../main/aht20.c ../main/climate.c ../components/reading/reading.c \
 *        -I../components/reading/include \
 *        -I../main -I../../components/board_io/include -I../../plugin/host/shim && ./test_aht20
 */
#include "aht20.h"
#include "esp_log.h"
#include "fake_sensor.h"
#include "reading_check.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;   /* the shim's log gate */

/* The bus: what each read returns, what was written, whether the rail is on. */
static uint8_t s_status, s_frame[7];
static bool s_answers, s_accepts;
static int s_writes, s_reads;
static uint8_t s_last[3], s_written[16][3];

bool i2c_part_transfer(void *part, const uint8_t *out, size_t out_size, uint8_t *in, size_t in_size)
{
    (void) part;
    if (out_size) {
        memcpy(s_last, out, out_size < 3 ? out_size : 3);
        memcpy(s_written[s_writes++ % 16], s_last, 3);
        return s_accepts;
    }
    if (!s_answers || !s_rail) {
        return false;
    }
    s_reads++;
    if (in_size == 1) {
        in[0] = s_status;
    } else if (in_size == 3) {
        in[0] = s_status, in[1] = 0x5A, in[2] = 0xA5;   /* a register's two bytes, which the reset writes back */
    } else {
        memcpy(in, s_frame, 7);
    }
    return true;
}

static uint32_t step(void) { return AHT20_DRIVER.step(&s_part, s_state); }

static bool written(int write, uint8_t first, uint8_t second, uint8_t third)
{
    const uint8_t *bytes = s_written[write % 16];
    return bytes[0] == first && bytes[1] == second && bytes[2] == third;
}

/* 25.00 C, 50.00 %RH; CRCs computed apart from aht20.h with a bitwise CRC-8 (0x31, 0xFF). */
static const uint8_t F_25_50[7] = {0x1c, 0x80, 0x00, 0x06, 0x00, 0x00, 0x4e};
static const uint8_t F_M10_100[7] = {0x1c, 0xff, 0xff, 0xf3, 0x33, 0x33, 0x25};

/* One whole cycle on a calibrated sensor; the delays it asked for, in order. */
static void cycle(const uint8_t *frame, uint32_t delays[3])
{
    s_status = 0x18;
    memcpy(s_frame, frame, 7);
    delays[0] = step();
    ok(s_rail, "the rail is on during the cycle");
    delays[1] = step();
    delays[2] = step();
}

static void test_readings(void)
{
    uint32_t delays[3];
    char json[16];
    const uint8_t check_bytes[2] = {0xBE, 0xEF};

    ok(aht20_crc8(check_bytes, 2) == 0x92, "CRC-8 of BE EF is the standard 0x92");
    ok(AHT20_DRIVER.chip == BOARD_IO_PART_AHT20 && AHT20_DRIVER.kinds[0] == &READING_TEMPERATURE
           && AHT20_DRIVER.kinds[1] == &READING_HUMIDITY && AHT20_DRIVER.state_size <= sizeof s_state, "the driver's row");
    s_answers = s_accepts = true;
    s_part.readings[0] = reading_claim(&READING_TEMPERATURE);
    s_part.readings[1] = reading_claim(&READING_HUMIDITY);
    ok(AHT20_DRIVER.open(&s_part, s_state) && !s_rail, "opens with the rail off");
    ok(!strcmp(env(), ""), "no reading before the first sample");

    cycle(F_25_50, delays);
    ok(delays[0] == 100 && delays[1] == 80 && delays[2] == 60000, "power-up 100 ms, conversion 80 ms, then a minute");
    ok(s_last[0] == 0xAC && s_last[1] == 0x33 && s_last[2] == 0x00, "the trigger command is AC 33 00");
    ok(!s_rail, "the rail is off once the sample is taken");
    ok(!strcmp(env(), "{\"temp_c\":25.00,\"rh\":50.00}"), "25.00 C and 50.00 %RH: the up/env line");
    ok(!reading_env_json(json, sizeof json), "a line that does not fit is refused, not cut");

    cycle(F_M10_100, delays);
    ok(!strcmp(env(), "{\"temp_c\":-10.00,\"rh\":100.00}"), "-10.00 C and 100.00 %RH: a negative temperature keeps its sign");
}

/* A corrupt frame is a miss that keeps the last reading once, and drops it on the second. */
static void test_misses(void)
{
    uint32_t delays[3];
    uint8_t bad[7];
    cycle(F_M10_100, delays);
    memcpy(bad, F_25_50, 7);
    bad[4] ^= 0x01;
    cycle(bad, delays);
    ok(delays[2] == 60000 && !s_rail, "a bad CRC ends the cycle with the rail off");
    ok(strstr(env(), "-10.00") != NULL, "one miss keeps the last reading");
    cycle(bad, delays);
    ok(!strcmp(env(), "{}"), "two misses in a row drop it: an empty object replaces a dead sensor's");
    memcpy(bad, F_25_50, 7);
    bad[0] |= 0x80;
    cycle(bad, delays);
    ok(!strcmp(env(), "{}") && !s_rail, "a frame still converting is not a reading");

    cycle(F_25_50, delays);
    ok(strstr(env(), "25.00") != NULL, "and it recovers");
}

/* Not ready (status & 0x18 != 0x18): registers 0x1B, 0x1C, 0x1E each written 00 00, read 5 ms on, and written back as
 * 0xB0 | register with the two bytes read 10 ms on; then the status again 10 ms on. */
static int reset_routine(void)
{
    int first = s_writes;
    uint32_t delays[7];
    for (int stage = 0; stage < 7; stage++) delays[stage] = step();
    for (int index = 0; index < 3; index++) {
        uint8_t reset = (uint8_t[]) {0x1B, 0x1C, 0x1E}[index];
        if (!written(first + 2 * index, reset, 0, 0) || !written(first + 2 * index + 1, 0xB0 | reset, 0x5A, 0xA5)) return 0;
    }
    return s_writes - first == 6 && delays[0] == 5 && delays[1] == 10 && delays[2] == 5 && delays[6] == 10;
}

static void test_init_and_silence(void)
{
    /* Bit 3 set, bit 4 clear: the 2020 edition would measure, V1.0.03 resets first; twice is all it gets. */
    s_status = 0x08;
    memcpy(s_frame, F_25_50, 7);
    step();
    ok(reset_routine(), "not ready: the 0x1B, 0x1C, 0x1E reset routine, then the status again");
    s_status = 0x18;
    ok(step() == 80 && s_last[0] == 0xAC, "ready now: trigger");
    step();
    s_status = 0x00;
    step();
    ok(reset_routine(), "the reset routine once");
    ok(reset_routine(), "and twice");
    ok(step() == 60000 && !s_rail, "never ready gives up with the rail off");

    /* No answer at all. */
    s_answers = false;
    int w = s_writes;
    step();
    ok(step() == 60000 && !s_rail && s_writes == w, "a silent sensor is a miss and gets no command");
    s_answers = true;
    s_accepts = false;
    step();
    s_status = 0x18;
    ok(step() == 60000 && !s_rail, "a refused trigger is a miss");
}

/* The AHT30: the same frame, and no register reset, which its manual does not define. */
static void test_aht30(void)
{
    uint32_t delays[3];
    ok(AHT30_DRIVER.chip == BOARD_IO_PART_AHT30 && AHT30_DRIVER.kinds[0] == &READING_TEMPERATURE
           && AHT30_DRIVER.kinds[1] == &READING_HUMIDITY && AHT30_DRIVER.step == AHT20_DRIVER.step, "the AHT30's row shares the AHT20's steps");
    memset(s_state, 0, sizeof s_state);   /* a part's state is zeroed when it attaches */
    ok(AHT30_DRIVER.open(&s_part, s_state), "opens");
    s_answers = s_accepts = true;
    memcpy(s_frame, F_M10_100, 7);
    s_status = 0x18;
    delays[0] = AHT30_DRIVER.step(&s_part, s_state);
    delays[1] = AHT30_DRIVER.step(&s_part, s_state);
    delays[2] = AHT30_DRIVER.step(&s_part, s_state);
    ok(delays[0] == 100 && delays[1] == 80 && delays[2] == 60000 && strstr(env(), "-10.00") != NULL, "an AHT30 frame reads as an AHT20's");
    int writes = s_writes;
    s_status = 0x08;
    AHT30_DRIVER.step(&s_part, s_state);
    ok(AHT30_DRIVER.step(&s_part, s_state) == 60000 && s_writes == writes && !s_rail, "not ready: a miss, nothing written");
}

/* A part that is not fitted (the BOX-3's AHT30 without its sensor dock) is probed each period and reports nothing. */
static void test_not_fitted(void)
{
    memset(s_state, 0, sizeof s_state);
    ok(AHT30_DRIVER.open(&s_part, s_state), "opens without a chip: the first step probes");
    reading_store(s_part.readings[0], READING_NONE);
    reading_store(s_part.readings[1], READING_NONE);
    s_answers = false;
    int writes = s_writes;
    for (int period = 0; period < 5; period++) {
        AHT30_DRIVER.step(&s_part, s_state);
        ok(AHT30_DRIVER.step(&s_part, s_state) == 60000 && !s_rail, "no answer: the next probe in a period");
    }
    ok(s_writes == writes && !strcmp(env(), "{}"), "no command and no reading while it does not answer");
    s_answers = true;
    s_status = 0x18;
    memcpy(s_frame, F_25_50, 7);
    AHT30_DRIVER.step(&s_part, s_state);
    AHT30_DRIVER.step(&s_part, s_state);
    AHT30_DRIVER.step(&s_part, s_state);
    ok(strstr(env(), "25.00") != NULL, "fitted later: it reads");
}

/* A second climate sensor reports as up/env's `_2` keys, after the first's. */
static void test_second_source(void)
{
    uint32_t delays[3];
    s_accepts = true;
    cycle(F_25_50, delays);
    sensor_part_t first = s_part;
    s_part.readings[0] = reading_claim(&READING_TEMPERATURE);
    s_part.readings[1] = reading_claim(&READING_HUMIDITY);
    cycle(F_M10_100, delays);
    ok(!strcmp(env(), "{\"temp_c\":25.00,\"rh\":50.00,\"temp_c_2\":-10.00,\"rh_2\":100.00}"), "two sources, the second as `_2`");
    reading_release(first.readings[0]);
    reading_release(first.readings[1]);
    ok(!strcmp(env(), "{\"temp_c_2\":-10.00,\"rh_2\":100.00}"), "the second keeps its name when the first detaches");
}

int main(void)
{
    test_readings();
    test_misses();
    test_init_and_silence();
    test_aht30();
    test_not_fitted();
    test_second_source();

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
