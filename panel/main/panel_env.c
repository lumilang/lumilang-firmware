/* The board's declared AHT20: power the rail, wait, trigger, wait, read, power it off. Steps are short so one
 * esp_timer chain drives them; no task, 12 bytes of state. @req DEV-32 @req HW-47 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aht20.h"
#include "esp_log.h"
#include "panel_env.h"

#if PANEL_ENV
enum { ST_IDLE, ST_WARM, ST_CONV };
enum { PERIOD_MS = 60000, WARM_MS = 100, CONV_MS = 80, INIT_MS = 10, MISS_MAX = 2, INIT_TRIES = 2 };
#define NONE 0xFFFFu   /* rh never reaches it: 10000 is the top */

static const char *TAG = "env";
static const panel_env_io_t *s_io;
static uint8_t s_st, s_tries, s_miss;
static volatile uint32_t s_word = NONE;   /* t_c100 << 16 | rh_c100 in one store: the LVGL task reads, the timer writes */

const board_env_t *panel_env_row(const char *board)
{
    for (const board_env_t *e = BOARD_ENV; e->board; e++) {
        if (board && !strcmp(e->board, board)) {
            return e;
        }
    }
    return NULL;
}

void panel_env_begin(const panel_env_io_t *io)
{
    s_io = io;
    s_st = ST_IDLE;
    s_miss = 0;
    s_word = NONE;
}

bool panel_env_get(int16_t *t, uint16_t *rh)
{
    uint32_t w = s_word;
    if ((w & 0xFFFF) == NONE) {
        return false;
    }
    *t = (int16_t) (w >> 16);
    *rh = (uint16_t) w;
    return true;
}

bool panel_env_json(char *out, size_t n)
{
    int16_t t;
    uint16_t rh;
    if (!panel_env_get(&t, &rh)) {
        return false;
    }
    int w = snprintf(out, n, "{\"temp_c\":%s%d.%02d,\"rh\":%u.%02u}", t < 0 ? "-" : "", abs(t) / 100, abs(t) % 100,
                     rh / 100, rh % 100);
    return w > 0 && (size_t) w < n;
}

/* A step that failed: power down, count the miss, and drop the reading after MISS_MAX so a dead sensor goes quiet. */
static uint32_t miss(const char *why)
{
    s_io->power(false);
    s_st = ST_IDLE;
    if (++s_miss >= MISS_MAX) {
        s_word = NONE;
    }
    ESP_LOGW(TAG, "sample failed: %s (%d in a row)", why, s_miss);
    return PERIOD_MS;
}

uint32_t panel_env_step(void)
{
    static const uint8_t init[3] = {0xBE, 0x08, 0x00}, trigger[3] = {0xAC, 0x33, 0x00};
    uint8_t f[7];
    if (s_st == ST_IDLE) {
        s_tries = 0;
        s_io->power(true);
        s_st = ST_WARM;
        return WARM_MS;
    }
    if (s_st == ST_WARM) {
        if (!s_io->read(f, 1)) {
            return miss("no answer");
        }
        if (!(f[0] & AHT20_CALIBRATED)) {
            return ++s_tries > INIT_TRIES || !s_io->write(init, 3) ? miss("not calibrated") : INIT_MS;
        }
        s_st = ST_CONV;
        return s_io->write(trigger, 3) ? CONV_MS : miss("trigger refused");
    }
    int16_t t;
    uint16_t rh;
    if (!s_io->read(f, 7) || !aht20_decode(f, &t, &rh)) {
        return miss("bad frame");
    }
    s_io->power(false);
    s_st = ST_IDLE;
    if (s_word == NONE || s_miss) {
        ESP_LOGI(TAG, "AHT20 %s%d.%02d C %u.%02u %%RH", t < 0 ? "-" : "", abs(t) / 100, abs(t) % 100, rh / 100, rh % 100);
    }
    s_miss = 0;
    s_word = ((uint32_t) (uint16_t) t << 16) | rh;
    return PERIOD_MS;
}

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"

enum { BUS_MS = 50 };
static i2c_master_dev_handle_t s_dev;
static esp_timer_handle_t s_timer;
static int s_pin, s_on;

static bool bus_write(const uint8_t *b, size_t n) { return i2c_master_transmit(s_dev, b, n, BUS_MS) == ESP_OK; }
static bool bus_read(uint8_t *b, size_t n) { return i2c_master_receive(s_dev, b, n, BUS_MS) == ESP_OK; }
static void rail(bool on) { gpio_set_level(s_pin, on ? s_on : !s_on); }

static void on_timer(void *arg)
{
    (void) arg;
    esp_timer_start_once(s_timer, (uint64_t) panel_env_step() * 1000);
}

/* I2C_NUM_1: the touch bus, where a board has one, is I2C_NUM_0. @req HW-37 */
void panel_env_start(const char *board)
{
    const board_env_t *e = panel_env_row(board);
    if (!e) {
        return;
    }
    static const panel_env_io_t io = {bus_write, bus_read, rail};
    i2c_master_bus_config_t bc = {.i2c_port = I2C_NUM_1, .sda_io_num = e->sda, .scl_io_num = e->scl,
                                  .clk_source = I2C_CLK_SRC_DEFAULT, .flags.enable_internal_pullup = true};
    i2c_master_bus_handle_t bus;
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = e->addr, .scl_speed_hz = 100000};
    const esp_timer_create_args_t ta = {.callback = on_timer, .name = "env"};
    s_pin = e->power;
    s_on = e->power_level;
    gpio_set_level(s_pin, !s_on);   /* level before direction: the rail never glitches */
    gpio_config_t o = {.pin_bit_mask = 1ULL << s_pin, .mode = GPIO_MODE_OUTPUT};
    if (gpio_config(&o) != ESP_OK || i2c_new_master_bus(&bc, &bus) != ESP_OK ||
        i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK || esp_timer_create(&ta, &s_timer) != ESP_OK) {
        ESP_LOGW(TAG, "%s: sensor not started", e->board);
        return;
    }
    panel_env_begin(&io);
    esp_timer_start_once(s_timer, 1000);
    ESP_LOGI(TAG, "%s: AHT20 on sda %d scl %d addr 0x%02x, rail GPIO %d", e->board, e->sda, e->scl, e->addr, s_pin);
}
#else
void panel_env_start(const char *board) { (void) board; }
#endif

#endif /* PANEL_ENV */
