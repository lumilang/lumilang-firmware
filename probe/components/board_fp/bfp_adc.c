/* @req HW-34 @req HW-37
 * The ADC half of the pin primitives, an object of its own: linking esp_adc runs its boot-time
 * self-calibration, which QEMU's SAR never finishes, so an image that reads no ADC (the panel on
 * the bench) leaves this file - and that constructor - out. */
#include "bfp_esp.h"

int bfp_esp_read_mv(int gpio, bfp_adc_unit_fn unit_of)
{
    adc_unit_t unit;
    adc_channel_t chan;
    adc_oneshot_unit_handle_t h;
    if (adc_oneshot_io_to_channel(gpio, &unit, &chan) != ESP_OK || !unit_of(unit, &h)) {
        return -1;
    }
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    int raw = 0;
    if (adc_oneshot_config_channel(h, chan, &ccfg) != ESP_OK || adc_oneshot_read(h, chan, &raw) != ESP_OK) {
        return -1;
    }
    return raw * 3100 / 4095;   /* uncalibrated: a level, not a reading */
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

static int hal_read_mv(void *ctx, int gpio)
{
    (void) ctx;
    return bfp_esp_read_mv(gpio, bfp_adc_unit);
}

static void hal_release(void *ctx, int gpio)
{
    (void) ctx;
    bfp_esp_release(gpio);
}

const bfp_hal_t *bfp_esp_hal(void)
{
    static const bfp_hal_t HAL = {.read_pull = hal_read_pull, .read_mv = hal_read_mv,
                                  .release = hal_release};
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
    }
}
