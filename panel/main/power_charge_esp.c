/* @req PWR-14. The bsense= pins on the chip: one esp_timer chain takes a window of reads, no task. */
#include "power_charge.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM && CONFIG_PANEL_CHARGE_STATUS
#include "board_io_power.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static board_io_sense_t s_charging, s_external;
static power_charge_window_t s_window;   /* the timer's while s_sampling, else the caller's */
static esp_timer_handle_t s_timer;
static volatile bool s_sampling;
static volatile power_charge_facts_t s_facts = { -1, -1, -1 };
static bool s_seen;   /* a window or its first read gave s_facts */
static uint32_t s_window_ms;

static int fact_holds(const board_io_sense_t *fact)
{
    return fact->form == BOARD_IO_SENSE_PIN ? gpio_get_level((gpio_num_t) fact->pin) == fact->level : -1;
}

static void sample(void *argument)
{
    (void) argument;
    power_charge_add(&s_window, fact_holds(&s_charging), fact_holds(&s_external));
    bool whole = s_window.samples >= POWER_CHARGE_SAMPLES;
    if (whole || !s_seen) s_facts = power_charge_facts(&s_window, s_facts);   /* a part window only before the first */
    s_seen = true;
    if (!whole && esp_timer_start_once(s_timer, POWER_CHARGE_SAMPLE_MS * 1000) == ESP_OK) return;
    s_sampling = false;   /* last: the caller may start the next window once it reads false */
}

static void start_window(uint32_t now_ms)
{
    s_window_ms = now_ms;
    s_window = (power_charge_window_t) { 0 };
    s_sampling = true;
    sample(NULL);
}

/* An open-drain status output pulls its active low: the chip's pull-up holds the other level where the board fits none. */
static bool take_pin(const board_io_sense_t *fact)
{
    if (fact->form != BOARD_IO_SENSE_PIN) return false;
    gpio_config_t pin = { .pin_bit_mask = 1ULL << fact->pin, .mode = GPIO_MODE_INPUT,
                          .pull_up_en = fact->level ? GPIO_PULLUP_DISABLE : GPIO_PULLUP_ENABLE };
    return gpio_config(&pin) == ESP_OK;
}

bool power_charge_open(const char *battery_sense)
{
    board_io_sense_t facts[BOARD_IO_SENSE_FACTS];
    if (s_timer || board_io_sense_parse(battery_sense, facts) <= 0) return false;
    s_charging = facts[0];
    s_external = facts[1];
    if (!take_pin(&s_charging)) s_charging.form = BOARD_IO_SENSE_NONE;
    if (!take_pin(&s_external)) s_external.form = BOARD_IO_SENSE_NONE;
    const esp_timer_create_args_t timer = { .callback = sample, .name = "charge" };
    if ((s_charging.form == BOARD_IO_SENSE_NONE && s_external.form == BOARD_IO_SENSE_NONE) || esp_timer_create(&timer, &s_timer) != ESP_OK) return false;
    start_window((uint32_t) (esp_timer_get_time() / 1000));
    ESP_LOGI("charge", "charger pins read: charging %d, external %d", s_facts.charging, s_facts.external);
    return true;
}

void power_charge_watch(uint32_t now_ms)
{
    if (s_timer && !s_sampling && now_ms - s_window_ms >= POWER_CHARGE_WINDOW_EVERY_MS) start_window(now_ms);
}

power_charge_facts_t power_charge_now(void)
{
    return s_facts;
}
#endif
