/* @req PWR-4 @req HW-132 */
#include "panel.h"
#include "power_battery.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel_adc.h"

static const char *TAG = "battery";

static void drive_enable(void *context, int pin, bool on)
{
    (void) context;
    gpio_set_direction((gpio_num_t) pin, GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t) pin, on ? 1 : 0);
}

static void wait_milliseconds(void *context, uint32_t milliseconds)
{
    (void) context;
    vTaskDelay(pdMS_TO_TICKS(milliseconds) + 1);
}

static bool read_calibrated(void *context, int adc, uint32_t *millivolts)
{
    (void) adc;
    return panel_adc_millivolts(context, millivolts) && *millivolts > 0;   /* 0 V is no battery, not an empty one */
}

bool power_battery_read(const power_battery_pins_t *pins, uint16_t *millivolts)
{
    panel_adc_t adc;
    if (!power_battery_declared(pins)) return false;
    if (!panel_adc_open(pins->adc, ADC_ATTEN_DB_12, &adc)) {
        ESP_LOGW(TAG, "no calibrated ADC on pin %d; no battery reading", pins->adc);
        return false;
    }
    power_battery_io_t io = { &adc, drive_enable, wait_milliseconds, read_calibrated };
    bool done = power_battery_sample(pins, &io, millivolts);
    panel_adc_close(&adc);
    return done;
}
#endif
