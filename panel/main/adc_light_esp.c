/* @req DEV-69 @req DEV-67. The light sensor the stored line's `light=` names, on the ADC unit it shares with the battery,
 * stepped by one esp_timer chain: no task, nothing held between steps but the unit's count. */
#include "adc_light.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "sdkconfig.h"

#if CONFIG_PANEL_SENSOR_ADC_LIGHT
#include "board_io_power.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "panel_adc.h"

static const char *TAG = "light";

static adc_light_t s_light;
static panel_adc_t s_adc;
static esp_timer_handle_t s_timer;

static bool read_millivolts(void *context, uint32_t *millivolts)
{
    return panel_adc_millivolts(context, millivolts);
}

static void power(void *context, bool on)
{
    (void) context;
    gpio_set_level(s_light.config.power, on ? s_light.config.power_level : !s_light.config.power_level);
}

static void on_timer(void *argument)
{
    (void) argument;
    const adc_light_io_t io = { &s_adc, read_millivolts, power };
    esp_timer_start_once(s_timer, (uint64_t) adc_light_step(&s_light, &io) * 1000);
}

/* A rail the line's pwr= already holds on is left alone: switching it would cut what else it feeds. */
static bool held_on(const char *power_enable, int gpio, int level)
{
    int pins[4], levels[4];
    for (int entry = 0, count = board_io_power_parse(power_enable, pins, levels); entry < count; entry++) {
        if (pins[entry] == gpio && levels[entry] == level) return true;
    }
    return false;
}

void adc_light_start(const int fields[ADC_LIGHT_FIELDS], const char *power_enable)
{
    if (s_timer || !adc_light_config(fields, &s_light.config)) return;
    if (s_light.config.power >= 0 && held_on(power_enable, s_light.config.power, s_light.config.power_level)) s_light.config.power = -1;
    /* 0 dB reads a photoresistor's low volts finest; a phototransistor reaches 2.9 V, which needs 12 dB. */
    adc_atten_t attenuation = s_light.config.kind == ADC_LIGHT_PHOTORESISTOR ? ADC_ATTEN_DB_0 : ADC_ATTEN_DB_12;
    if (!panel_adc_open(s_light.config.pin, attenuation, &s_adc)) {
        ESP_LOGW(TAG, "pin %d has no calibrated ADC; no light reading", s_light.config.pin);
        return;
    }
    if (s_light.config.power >= 0) {
        power(NULL, false);   /* level before direction: the rail never glitches on */
        gpio_config_t output = { .pin_bit_mask = 1ULL << s_light.config.power, .mode = GPIO_MODE_OUTPUT };
        gpio_config(&output);
    }
    const esp_timer_create_args_t arguments = { .callback = on_timer, .name = "light" };
    if (!(s_light.reading = reading_claim(adc_light_key(&s_light.config))) || esp_timer_create(&arguments, &s_timer) != ESP_OK) {
        ESP_LOGW(TAG, "no reading source or timer; no light reading");
        reading_release(s_light.reading);
        panel_adc_close(&s_adc);
        s_timer = NULL;
        return;
    }
    esp_timer_start_once(s_timer, (uint64_t) ADC_LIGHT_PERIOD_MS * 1000);
}
#endif
#endif
