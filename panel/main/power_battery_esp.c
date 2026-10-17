/* @req PWR-4 @req HW-132 */
#include "panel.h"
#include "power_battery.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "battery";

typedef struct {
    adc_oneshot_unit_handle_t unit;
    adc_cali_handle_t calibration;
    adc_channel_t channel;
} adc_context_t;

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
    adc_context_t *adc_context = context;
    int raw = 0, calibrated = 0;
    if (adc_oneshot_read(adc_context->unit, adc_context->channel, &raw) != ESP_OK) return false;
    if (adc_cali_raw_to_voltage(adc_context->calibration, raw, &calibrated) != ESP_OK || calibrated <= 0) return false;
    *millivolts = (uint32_t) calibrated;
    return true;
}

/* A chip with neither scheme has no calibrated figure, and a raw count would be a guess. */
static esp_err_t make_calibration(adc_unit_t unit, adc_cali_handle_t *calibration)
{
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t scheme = { .unit_id = unit, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    return adc_cali_create_scheme_curve_fitting(&scheme, calibration);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t scheme = { .unit_id = unit, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    return adc_cali_create_scheme_line_fitting(&scheme, calibration);
#else
    (void) unit; (void) calibration;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static void delete_calibration(adc_cali_handle_t calibration)
{
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_delete_scheme_curve_fitting(calibration);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_delete_scheme_line_fitting(calibration);
#else
    (void) calibration;
#endif
}

bool power_battery_read(const power_battery_pins_t *pins, uint16_t *millivolts)
{
    adc_context_t context = { 0 };
    adc_unit_t unit;
    if (!power_battery_declared(pins) || adc_oneshot_io_to_channel(pins->adc, &unit, &context.channel) != ESP_OK) return false;
    adc_oneshot_unit_init_cfg_t unit_config = { .unit_id = unit };
    if (adc_oneshot_new_unit(&unit_config, &context.unit) != ESP_OK) return false;
    bool done = false;
    adc_oneshot_chan_cfg_t channel_config = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_oneshot_config_channel(context.unit, context.channel, &channel_config) == ESP_OK
        && make_calibration(unit, &context.calibration) == ESP_OK) {
        power_battery_io_t io = { &context, drive_enable, wait_milliseconds, read_calibrated };
        done = power_battery_sample(pins, &io, millivolts);
        delete_calibration(context.calibration);
    } else {
        ESP_LOGW(TAG, "no calibrated ADC on pin %d; no battery reading", pins->adc);
    }
    adc_oneshot_del_unit(context.unit);
    return done;
}
#endif
