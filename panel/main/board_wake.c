/* @req PWR-9 */
#include "board_wake.h"

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_bit_defs.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32C3
#define PAD_WAKE 1
#else
#define PAD_WAKE 0
#endif

#if PAD_WAKE
static uint64_t s_pad_mask;   /* pads armed and not yet committed or since disarmed */
static int s_pad_level;
#endif

bool board_wake_pads_supported(void)
{
    return PAD_WAKE != 0;
}

bool board_wake_timer_arm(uint32_t seconds)
{
    return esp_sleep_enable_timer_wakeup((uint64_t) seconds * 1000000ULL) == ESP_OK;
}

void board_wake_timer_disarm(void)
{
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
}

#if CONFIG_IDF_TARGET_ESP32S3
static void prepare_pad(int pin, int pull)
{
    rtc_gpio_init((gpio_num_t) pin);
    rtc_gpio_set_direction((gpio_num_t) pin, RTC_GPIO_MODE_INPUT_ONLY);
    if (pull == BOARD_WAKE_PULL_DOWN) rtc_gpio_pullup_dis((gpio_num_t) pin);
    else rtc_gpio_pulldown_dis((gpio_num_t) pin);
    if (pull == BOARD_WAKE_PULL_UP) rtc_gpio_pullup_en((gpio_num_t) pin);
    else if (pull == BOARD_WAKE_PULL_DOWN) rtc_gpio_pulldown_en((gpio_num_t) pin);
    else rtc_gpio_pullup_dis((gpio_num_t) pin);
}
#elif CONFIG_IDF_TARGET_ESP32C3
static void prepare_pad(int pin, int pull)
{
    if (pull == BOARD_WAKE_PULL_UP) gpio_pullup_en((gpio_num_t) pin);
    else if (pull == BOARD_WAKE_PULL_DOWN) gpio_pulldown_en((gpio_num_t) pin);
    else gpio_pullup_dis((gpio_num_t) pin);
    gpio_hold_en((gpio_num_t) pin);
}
#endif

bool board_wake_pad_arm(int pin, int level, int pull)
{
#if PAD_WAKE
    if (pin < 0 || pin > 63 || (level != BOARD_WAKE_LEVEL_LOW && level != BOARD_WAKE_LEVEL_HIGH)) return false;
    if (s_pad_mask && level != s_pad_level) return false;   /* one level for the whole set on both chips */
    prepare_pad(pin, pull);
    s_pad_mask |= 1ULL << pin;
    s_pad_level = level;
    return true;
#else
    (void) pin; (void) level; (void) pull;
    return false;
#endif
}

void board_wake_pad_disarm(int pin)
{
#if PAD_WAKE
#if CONFIG_IDF_TARGET_ESP32S3
    rtc_gpio_deinit((gpio_num_t) pin);
#else
    gpio_hold_dis((gpio_num_t) pin);
#endif
    s_pad_mask &= ~(1ULL << pin);
    if (s_pad_mask) return;
#if CONFIG_IDF_TARGET_ESP32S3
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
#else
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
#endif
#else
    (void) pin;
#endif
}

void board_wake_pads_commit(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    esp_sleep_enable_ext1_wakeup_io(s_pad_mask, s_pad_level == BOARD_WAKE_LEVEL_LOW ? ESP_EXT1_WAKEUP_ANY_LOW : ESP_EXT1_WAKEUP_ANY_HIGH);
#elif CONFIG_IDF_TARGET_ESP32C3
    esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(s_pad_mask, s_pad_level == BOARD_WAKE_LEVEL_LOW ? ESP_GPIO_WAKEUP_GPIO_LOW : ESP_GPIO_WAKEUP_GPIO_HIGH);
#endif
}

uint32_t board_wake_causes(uint64_t *pad_mask)
{
    uint32_t causes = esp_sleep_get_wakeup_causes();
    *pad_mask = 0;
#if CONFIG_IDF_TARGET_ESP32S3
    if (causes & BIT(ESP_SLEEP_WAKEUP_EXT1)) *pad_mask = esp_sleep_get_ext1_wakeup_status();
#elif CONFIG_IDF_TARGET_ESP32C3
    if (causes & BIT(ESP_SLEEP_WAKEUP_GPIO)) *pad_mask = esp_sleep_get_gpio_wakeup_status();
#endif
    return (causes & BIT(ESP_SLEEP_WAKEUP_TIMER) ? BOARD_WAKE_CAUSE_TIMER : 0) |
           (causes & (BIT(ESP_SLEEP_WAKEUP_EXT1) | BIT(ESP_SLEEP_WAKEUP_GPIO)) ? BOARD_WAKE_CAUSE_PAD : 0);
}

#ifdef BOARD_WAKE_PAD_SELFTEST
int board_wake_selftest(uint64_t deep_pad_mask)
{
    int differ = 0;
    for (int pin = 0; pin < 64; pin++) {
        bool table = (deep_pad_mask >> pin & 1u) != 0;
        bool idf = pin < GPIO_NUM_MAX && esp_sleep_is_valid_wakeup_gpio((gpio_num_t) pin);
        if (table != idf) {
            differ++;
            ESP_LOGW("wake", "pad %d: the table says %s, ESP-IDF says %s", pin, table ? "wakes" : "does not", idf ? "wakes" : "does not");
        }
    }
    ESP_LOGI("wake", "pad self-test: %d pad(s) differ", differ);
    return differ;
}
#endif
#endif
