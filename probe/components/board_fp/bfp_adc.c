/* @req HW-34 @req HW-37 @req HW-12
 * The ADC half of the pin primitives, an object of its own: linking esp_adc runs its boot-time
 * self-calibration, which QEMU's SAR never finishes, so an image that reads no ADC (the panel on
 * the bench) leaves this file - and that constructor - out. */
#include "bfp_esp.h"

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_rom_sys.h"
#include "sdkconfig.h"

static adc_cali_handle_t s_calibration[2];
static bool s_calibration_tried[2], s_curve_fitting[2];
static const char *s_scheme[2];
static board_fingerprint_above_rail_t s_above_rail[2];

/* A part with no calibration eFuse gets a default whose error nobody can bound: the scheme is recorded. */
static void calibration_open(adc_unit_t unit, int index)
{
    if (s_calibration_tried[index]) {
        return;
    }
    s_calibration_tried[index] = true;
    s_scheme[index] = "none";
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t curve = {.unit_id = unit, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_cali_create_scheme_curve_fitting(&curve, &s_calibration[index]) == ESP_OK) {
        s_scheme[index] = "curve_fitting";
        s_curve_fitting[index] = true;
        return;
    }
    s_calibration[index] = NULL;
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t line = {.unit_id = unit, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT,
#if CONFIG_IDF_TARGET_ESP32
                                           .default_vref = 1100,
#endif
    };
    const char *scheme = "line_fitting";
#if CONFIG_IDF_TARGET_ESP32
    adc_cali_line_fitting_efuse_val_t efuse;
    scheme = adc_cali_scheme_line_fitting_check_efuse(&efuse) != ESP_OK ? "line_fitting/unknown_efuse"
             : efuse == ADC_CALI_LINE_FITTING_EFUSE_VAL_EFUSE_TP   ? "line_fitting/efuse_tp"
             : efuse == ADC_CALI_LINE_FITTING_EFUSE_VAL_EFUSE_VREF ? "line_fitting/efuse_vref"
                                                                   : "line_fitting/default_vref";
#endif
    if (adc_cali_create_scheme_line_fitting(&line, &s_calibration[index]) == ESP_OK) {
        s_scheme[index] = scheme;
    } else {
        s_calibration[index] = NULL;
    }
#endif
}

const char *board_fingerprint_adc_scheme(int unit)
{
    return unit >= 0 && unit < 2 && s_calibration_tried[unit] ? s_scheme[unit] : NULL;
}

bool board_fingerprint_adc_above_rail(int unit, board_fingerprint_above_rail_t *out)
{
    if (unit < 0 || unit > 1 || !s_above_rail[unit].seen) {
        return false;
    }
    *out = s_above_rail[unit];
    return true;
}

int board_fingerprint_read_millivolts(int gpio, bool up, bool down, bfp_adc_unit_fn unit_of)
{
    adc_unit_t unit;
    adc_channel_t channel;
    adc_oneshot_unit_handle_t handle;
    if (adc_oneshot_io_to_channel(gpio, &unit, &channel) != ESP_OK || !unit_of(unit, &handle)) {
        return -1;
    }
    int index = unit == ADC_UNIT_1 ? 0 : 1;
    calibration_open(unit, index);
    adc_oneshot_chan_cfg_t config = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_oneshot_config_channel(handle, channel, &config) != ESP_OK) {
        return -1;
    }
    /* Configuring the channel floated the pad (gpio_config_as_analog): without this the reading is residual charge. */
    if (up) {
        gpio_pullup_en(gpio);
    } else {
        gpio_pullup_dis(gpio);
    }
    if (down) {
        gpio_pulldown_en(gpio);
    } else {
        gpio_pulldown_dis(gpio);
    }
    esp_rom_delay_us(BOARD_FINGERPRINT_ADC_SETTLE_US);
    int64_t sum = 0;
    int count = 0;
    for (int sample = 0; sample < BOARD_FINGERPRINT_ADC_SAMPLES; sample++) {
        int raw = 0;
        if (adc_oneshot_read(handle, channel, &raw) == ESP_OK) {
            sum += raw;
            count++;
        }
    }
    if (!count) {
        return -1;
    }
    int raw = (int) (sum / count), millivolts = -1;
    if (!s_calibration[index] || adc_cali_raw_to_voltage(s_calibration[index], raw, &millivolts) != ESP_OK) {
        return raw * 3100 / 4095;   /* uncalibrated: the record's scheme says none */
    }
    if (millivolts > BOARD_FINGERPRINT_CEILING_MILLIVOLTS) {
        s_above_rail[index] = (board_fingerprint_above_rail_t) {.seen = true, .raw = raw, .millivolts = millivolts};
    }
    return board_fingerprint_rail_checked(millivolts);
}

/* ---- the one owner of the ADC units, and a HAL over it ------------------ */

static adc_oneshot_unit_handle_t s_unit[2];
static bool s_refused[2];

bool bfp_adc_unit(adc_unit_t unit, adc_oneshot_unit_handle_t *out)
{
    int i = unit == ADC_UNIT_1 ? 0 : 1;
    if (!s_unit[i] && !s_refused[i]) {
        adc_oneshot_unit_init_cfg_t u = {.unit_id = unit};
        s_refused[i] = adc_oneshot_new_unit(&u, &s_unit[i]) != ESP_OK;
    }
    *out = s_unit[i];
    return s_unit[i] != NULL;
}

static int hal_read_pull(void *ctx, int gpio, bool up, bool *moved)
{
    (void) ctx;
    return bfp_esp_read_pull(gpio, up, moved);
}

static int hal_read_millivolts(void *context, int gpio, bool up, bool down)
{
    (void) context;
    return board_fingerprint_read_millivolts(gpio, up, down, bfp_adc_unit);
}

static void hal_release(void *ctx, int gpio)
{
    (void) ctx;
    bfp_esp_release(gpio);
}

static const char *hal_adc_scheme(void *context, int unit)
{
    (void) context;
    return board_fingerprint_adc_scheme(unit);
}

const bfp_hal_t *bfp_esp_hal(void)
{
    static const bfp_hal_t HAL = {.read_pull = hal_read_pull, .read_millivolts = hal_read_millivolts,
                                  .release = hal_release, .adc_scheme = hal_adc_scheme};
    return &HAL;
}

void bfp_esp_hal_done(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_unit[i]) {
            adc_oneshot_del_unit(s_unit[i]);
            s_unit[i] = NULL;
        }
        s_refused[i] = false;
        if (s_calibration[i]) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
            if (s_curve_fitting[i]) {
                adc_cali_delete_scheme_curve_fitting(s_calibration[i]);
            }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
            if (!s_curve_fitting[i]) {
                adc_cali_delete_scheme_line_fitting(s_calibration[i]);
            }
#endif
            s_calibration[i] = NULL;
        }
        s_calibration_tried[i] = s_curve_fitting[i] = false;
    }
}
