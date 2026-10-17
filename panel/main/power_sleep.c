/* @req PWR-1 @req PWR-2 */
#include "power_sleep.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include <time.h>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_bit_defs.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "power_config.h"
#include "power_state.h"
#include "power_store.h"

static const char *TAG = "power";

#define HELD_PINS_MAX 8
#define WAKE_KEY_WINDOW_MS 3000   /* a press that began before boot shows up in this long, else it was let go */
#define SETTLE_MS 15000           /* stand-in for "the retained screen arrived" until the wake path asks the broker (PWR-2) */
#define POLL_MS 1000              /* the OTA state is read from flash: once a second is plenty */
#define QUIET_MS 2000             /* the glass is still and nothing was drawn for this long */
#define CLOCK_KNOWN_EPOCH 1700000000

static RTC_NOINIT_ATTR power_record_t s_record;   /* RTC slow memory: kept across deep sleep, random at power-on */
static power_state_t s_state;
static power_config_t s_config;
static uint32_t s_wake_keys;
static int s_held[HELD_PINS_MAX];
static int s_held_count;
static bool s_key_pending;
static bool s_unconfirmed_leased;
static bool s_active;

/* Chips that hold each pad on its own (the P4) have no global switch. */
static void hold_all_pads(bool on)
{
#if !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP
    if (on) gpio_deep_sleep_hold_en();
    else gpio_deep_sleep_hold_dis();
#else
    (void) on;
#endif
}

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static power_chip_t this_chip(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    return POWER_CHIP_ESP32S3;
#elif CONFIG_IDF_TARGET_ESP32C3
    return POWER_CHIP_ESP32C3;
#else
    return POWER_CHIP_OTHER;
#endif
}

void power_hold_note(int gpio)
{
    gpio_hold_dis((gpio_num_t) gpio);
    for (int slot = 0; slot < s_held_count; slot++)
        if (s_held[slot] == gpio) return;
    if (s_held_count < HELD_PINS_MAX) s_held[s_held_count++] = gpio;
    else ESP_LOGW(TAG, "GPIO %d is not latched for sleep: %d pins already are", gpio, HELD_PINS_MAX);
}

void power_boot(const panel_config_t *config)
{
    bool after_deep_sleep = esp_reset_reason() == ESP_RST_DEEPSLEEP;
    if (after_deep_sleep) hold_all_pads(false);
    bool record_kept = after_deep_sleep && power_record_valid(&s_record);
    if (!record_kept) power_record_reset(&s_record);

    power_wake_t wake = POWER_WAKE_FIRST;   /* power-on, a restart, an update, a crash or a bad record: stay for the window */
    if (record_kept) {
        uint32_t causes = esp_sleep_get_wakeup_causes();
        wake = causes & (BIT(ESP_SLEEP_WAKEUP_EXT1) | BIT(ESP_SLEEP_WAKEUP_GPIO)) ? POWER_WAKE_KEY : POWER_WAKE_TIMER;
    }
    power_store_load(&s_config);
    s_wake_keys = power_wake_keys(this_chip(), config->keys);
    s_active = s_config.mode == POWER_MODE_DEEP;
    if (s_config.mode == POWER_MODE_LIGHT) ESP_LOGW(TAG, "light sleep is not built; the panel stays awake");
    s_key_pending = wake == POWER_WAKE_KEY;
    power_wake_begin(&s_state, s_config.mode, wake, 0, now_ms());
    ESP_LOGI(TAG, "wake %s, sleep %s, wake keys 0x%x, record seq %u",
             wake == POWER_WAKE_KEY ? "key" : wake == POWER_WAKE_TIMER ? "timer" : "first",
             s_config.mode == POWER_MODE_OFF ? "off" : s_config.mode == POWER_MODE_LIGHT ? "light" : "deep",
             (unsigned) s_wake_keys, (unsigned) s_record.sequence);
}

bool power_wake_key_consumed(void)
{
    if (!s_key_pending) return false;
    s_key_pending = false;
    return now_ms() < WAKE_KEY_WINDOW_MS + s_state.awake_since_ms;
}

void power_key_activity(void)
{
    power_key_pressed(&s_state, now_ms());
}

static uint32_t minute_of_day(void)
{
    time_t now = time(NULL);
    struct tm local;
    if (now < CLOCK_KNOWN_EPOCH || !localtime_r(&now, &local)) return 1440;
    return (uint32_t) (local.tm_hour * 60 + local.tm_min);
}

/* Wake on the timer, and on the keys the chip can wake on. A key's pull-up is also held through the sleep. */
static void arm_wake_sources(uint32_t seconds)
{
    esp_sleep_enable_timer_wakeup((uint64_t) seconds * 1000000ULL);
    if (!s_wake_keys) return;
    for (int gpio = 0; gpio < 32; gpio++) {
        if (!(s_wake_keys & (1u << gpio))) continue;
#if CONFIG_IDF_TARGET_ESP32S3
        rtc_gpio_init((gpio_num_t) gpio);
        rtc_gpio_set_direction((gpio_num_t) gpio, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pulldown_dis((gpio_num_t) gpio);
        rtc_gpio_pullup_en((gpio_num_t) gpio);
#elif CONFIG_IDF_TARGET_ESP32C3
        gpio_pullup_en((gpio_num_t) gpio);
        gpio_hold_en((gpio_num_t) gpio);
#endif
    }
#if CONFIG_IDF_TARGET_ESP32S3
    esp_sleep_enable_ext1_wakeup_io(s_wake_keys, ESP_EXT1_WAKEUP_ANY_LOW);
#elif CONFIG_IDF_TARGET_ESP32C3
    esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(s_wake_keys, ESP_GPIO_WAKEUP_GPIO_LOW);
#endif
}

static void latch_rails(void)
{
    for (int slot = 0; slot < s_held_count; slot++) gpio_hold_en((gpio_num_t) s_held[slot]);
    hold_all_pads(true);
}

static void enter_sleep(bool work_unfinished)
{
    uint32_t seconds = power_config_interval(&s_config, minute_of_day(), false);
    seconds = power_backoff_seconds(seconds, s_record.failures);
    seconds = power_clamp_interval(POWER_MODE_DEEP, power_spread_seconds(seconds, esp_random() % 1001));
    power_record_wake_end(&s_record, seconds, work_unfinished);
    ESP_LOGI(TAG, "deep sleep for %u s%s, wake keys 0x%x", (unsigned) seconds, work_unfinished ? " (the wake did not finish)" : "",
             (unsigned) s_wake_keys);
    panel_display_power_down();
    arm_wake_sources(seconds);
    latch_rails();
    esp_deep_sleep_start();
}

void power_service(bool network_ready)
{
    static uint32_t last_ms;
    uint32_t now = now_ms();
    if (!s_active || now - last_ms < POLL_MS) return;
    last_ms = now;
    if (!panel_display_is_epd()) {
        ESP_LOGW(TAG, "deep sleep needs a panel that holds its image without power; staying awake");
        s_active = false;
        return;
    }
    bool unconfirmed = panel_ota_unconfirmed();
    if (unconfirmed && !s_unconfirmed_leased) power_lease_take(&s_state, POWER_LEASE_UNCONFIRMED_IMAGE, now);
    if (!unconfirmed) power_lease_release(&s_state, POWER_LEASE_UNCONFIRMED_IMAGE);
    s_unconfirmed_leased = unconfirmed;
    if (!s_state.work_done && network_ready && panel_display_quiet_ms() >= QUIET_MS && now - s_state.awake_since_ms >= SETTLE_MS)
        power_work_done(&s_state);
    power_decision_t decision = power_decide(&s_state, now);
    if (decision == POWER_STAY || panel_display_quiet_ms() < QUIET_MS) return;
    enter_sleep(decision == POWER_SLEEP_FORCED);
}
#endif
