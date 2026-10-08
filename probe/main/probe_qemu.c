/* @req HW-34
 * PROBE_QEMU=1 builds only: QEMU's SAR never raises "conversion done", so esp_adc's boot
 * calibration and every oneshot read would spin forever. Here both return at once: no
 * calibration code, no reading (every mv is -1, as on a pin with no ADC). Never in a shipped image. */
#include <stdbool.h>
#include <stdint.h>

#include "esp_adc/adc_oneshot.h"

uint32_t __wrap_adc_hal_self_calibration(int adc_n, int atten, bool internal_gnd)
{
    (void) adc_n;
    (void) atten;
    (void) internal_gnd;
    return 0;
}

esp_err_t __wrap_adc_oneshot_read(adc_oneshot_unit_handle_t handle, adc_channel_t chan, int *out_raw)
{
    (void) handle;
    (void) chan;
    *out_raw = 0;
    return ESP_ERR_TIMEOUT;
}
