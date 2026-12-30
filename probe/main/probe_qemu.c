/* @req HW-34
 * PROBE_QEMU=1 builds only: QEMU's SAR never raises "conversion done", so esp_adc's boot
 * calibration and every oneshot read would spin forever. Here both return at once: no
 * calibration code, no reading (every mv is -1, as on a pin with no ADC). Never in a shipped image. */
#include <stdbool.h>
#include <stdint.h>

#include "esp_adc/adc_oneshot.h"
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "soc/lcd_cam_struct.h"
#define LCD_DONE (*(volatile uint32_t *) &LCD_CAM.lc_dma_int_st)
#elif CONFIG_IDF_TARGET_ESP32
#include "soc/i2s_struct.h"
#define LCD_DONE (*(volatile uint32_t *) &I2S0.int_st)
#endif

#ifdef LCD_DONE
/* @req HW-8. QEMU has no LCD peripheral: its registers are plain RTC memory here (main/CMakeLists.txt), and it always says the transfer is
 * over, so that the i80 driver's first one ends and qemu_drive.py can read the open bus's pads. */
static void __attribute__((constructor)) lcd_always_done(void)
{
    LCD_DONE = UINT32_MAX;
}
#endif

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
