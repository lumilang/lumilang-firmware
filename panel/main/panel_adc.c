/* @req DEV-69 @req PWR-4 */
#include "panel_adc.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "esp_adc/adc_cali_scheme.h"
#include "sdkconfig.h"

/* A chip with neither scheme has no calibrated figure, and a raw count would be a guess. */
static esp_err_t make_calibration(adc_unit_t unit, adc_atten_t attenuation, adc_cali_handle_t *calibration)
{
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t scheme = { .unit_id = unit, .atten = attenuation, .bitwidth = ADC_BITWIDTH_DEFAULT };
    return adc_cali_create_scheme_curve_fitting(&scheme, calibration);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t scheme = { .unit_id = unit, .atten = attenuation, .bitwidth = ADC_BITWIDTH_DEFAULT };
    return adc_cali_create_scheme_line_fitting(&scheme, calibration);
#else
    (void) unit; (void) attenuation; (void) calibration;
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

static bool configure(panel_adc_t *adc, adc_atten_t attenuation)
{
    adc_oneshot_chan_cfg_t channel_config = { .atten = attenuation, .bitwidth = ADC_BITWIDTH_DEFAULT };
    return adc_oneshot_config_channel(adc->handle, adc->channel, &channel_config) == ESP_OK
        && make_calibration(adc->unit, attenuation, &adc->calibration) == ESP_OK;
}

#if CONFIG_PANEL_SENSOR_ADC_LIGHT
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* Two users (the battery, the light sensor) may share a unit only where the light driver is built; elsewhere the battery
 * alone claims and frees it, as before. */
static struct {
    adc_oneshot_unit_handle_t handle;
    uint8_t users;
} s_units[SOC_ADC_PERIPH_NUM];
static SemaphoreHandle_t s_lock;   /* guards s_units and channel configuration, which IDF leaves to the caller; on the heap */
static portMUX_TYPE s_lock_made = portMUX_INITIALIZER_UNLOCKED;

static void give_unit(adc_unit_t unit)
{
    if (!--s_units[unit].users) {
        adc_oneshot_del_unit(s_units[unit].handle);
        s_units[unit].handle = NULL;
    }
}

bool panel_adc_open(int gpio, adc_atten_t attenuation, panel_adc_t *adc)
{
    if (adc_oneshot_io_to_channel(gpio, &adc->unit, &adc->channel) != ESP_OK) return false;
    if (!s_lock) {   /* made outside the critical section, which may not allocate; a second caller's copy is dropped */
        SemaphoreHandle_t made = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_lock_made);
        if (!s_lock) s_lock = made, made = NULL;
        portEXIT_CRITICAL(&s_lock_made);
        if (made) vSemaphoreDelete(made);
        if (!s_lock) return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    adc_oneshot_unit_init_cfg_t unit_config = { .unit_id = adc->unit };
    bool held = s_units[adc->unit].users || adc_oneshot_new_unit(&unit_config, &s_units[adc->unit].handle) == ESP_OK;
    if (held) s_units[adc->unit].users++;
    adc->handle = s_units[adc->unit].handle;
    bool done = held && configure(adc, attenuation);
    if (held && !done) give_unit(adc->unit);
    xSemaphoreGive(s_lock);
    return done;
}

void panel_adc_close(panel_adc_t *adc)
{
    delete_calibration(adc->calibration);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    give_unit(adc->unit);
    xSemaphoreGive(s_lock);
}
#else
bool panel_adc_open(int gpio, adc_atten_t attenuation, panel_adc_t *adc)
{
    if (adc_oneshot_io_to_channel(gpio, &adc->unit, &adc->channel) != ESP_OK) return false;
    adc_oneshot_unit_init_cfg_t unit_config = { .unit_id = adc->unit };
    if (adc_oneshot_new_unit(&unit_config, &adc->handle) != ESP_OK) return false;
    if (configure(adc, attenuation)) return true;
    adc_oneshot_del_unit(adc->handle);
    return false;
}

void panel_adc_close(panel_adc_t *adc)
{
    delete_calibration(adc->calibration);
    adc_oneshot_del_unit(adc->handle);
}
#endif

bool panel_adc_millivolts(const panel_adc_t *adc, uint32_t *millivolts)
{
    int raw = 0, calibrated = 0;
    if (adc_oneshot_read(adc->handle, adc->channel, &raw) != ESP_OK) return false;   /* IDF: thread-safe */
    if (adc_cali_raw_to_voltage(adc->calibration, raw, &calibrated) != ESP_OK || calibrated < 0) return false;
    *millivolts = (uint32_t) calibrated;
    return true;
}
#endif
