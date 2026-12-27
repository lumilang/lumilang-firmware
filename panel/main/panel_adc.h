#pragma once
/* @req DEV-69 @req PWR-4. A calibrated ADC pin, its unit shared: ESP-IDF lets a unit be claimed once, and the battery and a light
 * sensor may sit on the same one, so with the light driver built each user holds a count on it, not the unit. ESP only. */
#include <stdbool.h>
#include <stdint.h>

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"

typedef struct {
    adc_unit_t unit;
    adc_channel_t channel;
    adc_oneshot_unit_handle_t handle;   /* the unit's, shared with its other users where the light driver is built */
    adc_cali_handle_t calibration;
} panel_adc_t;

/* `gpio`'s channel at `attenuation`, calibrated; false (nothing held) for a pin with no ADC or a chip without calibration. */
bool panel_adc_open(int gpio, adc_atten_t attenuation, panel_adc_t *adc);
/* One calibrated read, 0 mV included; false when the read fails (ADC2 lent to Wi-Fi). Any task. */
bool panel_adc_millivolts(const panel_adc_t *adc, uint32_t *millivolts);
/* Gives back what open took; the unit is freed with its last user. */
void panel_adc_close(panel_adc_t *adc);
#endif
