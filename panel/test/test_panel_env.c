/* @req DEV-32 @req HW-47
 * The AHT20 reading and its sample cycle against a fake bus: frame maths with an independently computed CRC,
 * every refusal, the power rail off after every cycle, and a dead sensor going quiet.
 *
 *     cc -Wall -Wextra -Werror -o test_panel_env test_panel_env.c ../main/panel_env.c \
 *        -I../main -I../../plugin/host/shim && ./test_panel_env
 */
#include <stdio.h>
#include <string.h>

#include "aht20.h"
#include "esp_log.h"
#include "panel_env.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;   /* the shim's log gate */

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

/* The bus: what each read returns, what was written, whether the rail is on. */
static uint8_t s_status, s_frame[7];
static bool s_answers, s_rail, s_accepts;
static int s_writes;
static uint8_t s_last[3];

static bool fake_write(const uint8_t *b, size_t n)
{
    memcpy(s_last, b, n < 3 ? n : 3);
    s_writes++;
    return s_accepts;
}
static bool fake_read(uint8_t *b, size_t n)
{
    if (!s_answers || !s_rail) {
        return false;
    }
    if (n == 1) {
        b[0] = s_status;
    } else {
        memcpy(b, s_frame, 7);
    }
    return true;
}
static void fake_power(bool on) { s_rail = on; }
static const panel_env_io_t IO = {fake_write, fake_read, fake_power};

/* 25.00 C, 50.00 %RH; CRCs computed apart from aht20.h with a bitwise CRC-8 (0x31, 0xFF). */
static const uint8_t F_25_50[7] = {0x1c, 0x80, 0x00, 0x06, 0x00, 0x00, 0x4e};
static const uint8_t F_M10_100[7] = {0x1c, 0xff, 0xff, 0xf3, 0x33, 0x33, 0x25};

/* One whole cycle on a calibrated sensor; the delays it asked for, in order. */
static void cycle(const uint8_t *frame, uint32_t d[3])
{
    s_status = 0x18;
    memcpy(s_frame, frame, 7);
    d[0] = panel_env_step();
    ok(s_rail, "the rail is on during the cycle");
    d[1] = panel_env_step();
    d[2] = panel_env_step();
}

static void test_readings(void)
{
    uint32_t d[3];
    int16_t t = 0;
    uint16_t rh = 0;
    char json[48];
    const uint8_t check_bytes[2] = {0xBE, 0xEF};

    ok(aht20_crc8(check_bytes, 2) == 0x92, "CRC-8 of BE EF is the standard 0x92");
    s_answers = s_accepts = true;
    panel_env_begin(&IO);
    ok(!panel_env_get(&t, &rh) && !panel_env_json(json, sizeof json), "no reading before the first sample");

    cycle(F_25_50, d);
    ok(d[0] == 100 && d[1] == 80 && d[2] == 60000, "power-up 100 ms, conversion 80 ms, then a minute");
    ok(s_last[0] == 0xAC && s_last[1] == 0x33 && s_last[2] == 0x00, "the trigger command is AC 33 00");
    ok(!s_rail, "the rail is off once the sample is taken");
    ok(panel_env_get(&t, &rh) && t == 2500 && rh == 5000, "25.00 C and 50.00 %RH");
    ok(panel_env_json(json, sizeof json) && !strcmp(json, "{\"temp_c\":25.00,\"rh\":50.00}"), "the up/env line");
    ok(!panel_env_json(json, 10), "a line that does not fit is refused, not cut");

    cycle(F_M10_100, d);
    ok(panel_env_get(&t, &rh) && t == -1000 && rh == 10000, "-10.00 C and 100.00 %RH");
    ok(panel_env_json(json, sizeof json) && !strcmp(json, "{\"temp_c\":-10.00,\"rh\":100.00}"), "a negative temperature keeps its sign");

}

/* A corrupt frame is a miss that keeps the last reading once, and drops it on the second. */
static void test_misses(void)
{
    uint32_t d[3];
    int16_t t = 0;
    uint16_t rh = 0;
    uint8_t bad[7];
    cycle(F_M10_100, d);
    memcpy(bad, F_25_50, 7);
    bad[4] ^= 0x01;
    cycle(bad, d);
    ok(d[2] == 60000 && !s_rail, "a bad CRC ends the cycle with the rail off");
    ok(panel_env_get(&t, &rh) && t == -1000, "one miss keeps the last reading");
    cycle(bad, d);
    ok(!panel_env_get(&t, &rh), "two misses in a row drop it: a dead sensor goes quiet");
    memcpy(bad, F_25_50, 7);
    bad[0] |= 0x80;
    cycle(bad, d);
    ok(!panel_env_get(&t, &rh) && !s_rail, "a frame still converting is not a reading");

    cycle(F_25_50, d);
    ok(panel_env_get(&t, &rh) && t == 2500, "and it recovers");

}

static void test_init_and_silence(void)
{
    uint32_t d[3];
    (void)d;
    int16_t t = 0;
    uint16_t rh = 0;
    (void)t;
    (void)rh;
    /* Uncalibrated: the init command, 10 ms, then the status again; twice is all it gets. */
    s_status = 0x00;
    memcpy(s_frame, F_25_50, 7);
    panel_env_step();
    ok(panel_env_step() == 10 && s_last[0] == 0xBE, "uncalibrated: init BE 08 00, back in 10 ms");
    s_status = 0x08;
    ok(panel_env_step() == 80 && s_last[0] == 0xAC, "calibrated now: trigger");
    panel_env_step();
    s_status = 0x00;
    panel_env_step();
    panel_env_step();
    panel_env_step();
    ok(panel_env_step() == 60000 && !s_rail, "never calibrating gives up with the rail off");

    /* No answer at all. */
    s_answers = false;
    int w = s_writes;
    panel_env_step();
    ok(panel_env_step() == 60000 && !s_rail && s_writes == w, "a silent sensor is a miss and gets no command");
    s_answers = true;
    s_accepts = false;
    panel_env_step();
    s_status = 0x18;
    ok(panel_env_step() == 60000 && !s_rail, "a refused trigger is a miss");

}

int main(void)
{
    test_readings();
    test_misses();
    test_init_and_silence();
    ok(panel_env_row("nm-epd-420") && panel_env_row("nm-epd-420")->sda == 39 && panel_env_row("nm-epd-420")->scl == 38 &&
           panel_env_row("nm-epd-420")->addr == 0x38 && panel_env_row("nm-epd-420")->power == 40 &&
           panel_env_row("nm-epd-420")->power_level == 1,
       "nm-epd-420 declares SDA 39, SCL 38, 0x38, rail GPIO 40 high");
    ok(!panel_env_row("esp32-4848s040c") && !panel_env_row("lab-x") && !panel_env_row(NULL),
       "a board that declares no sensor has no row: nothing is started");

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
