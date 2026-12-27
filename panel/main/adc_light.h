#pragma once
/*
 * A light sensor on an ADC pin, as the setup line's `light=` states it (DEV-69): a phototransistor over its load resistor
 * reports `lux`, a photoresistor under a pull-up reports `light_pct`. Pure logic, no IDF: adc_light_esp.c is the ADC, the
 * power pin and the timer, so panel/test/test_adc_light.c drives it with a fake ADC.
 * @req DEV-69 @req DEV-67
 */
#include <stdbool.h>
#include <stdint.h>

#include "reading.h"

/* The line's six numbers, in order; -1 for what the board lacks. */
enum { ADC_LIGHT_PIN, ADC_LIGHT_KIND, ADC_LIGHT_LOAD_OHMS, ADC_LIGHT_PULL_UP_OHMS, ADC_LIGHT_POWER, ADC_LIGHT_POWER_LEVEL, ADC_LIGHT_FIELDS };

typedef enum {
    ADC_LIGHT_PHOTOTRANSISTOR = 1,   /* emitter over the load to ground: the volts are the photocurrent times the load */
    ADC_LIGHT_PHOTORESISTOR = 2,     /* sensor to ground, the pull-up from the 3.3 V rail, the load (if any) beside the sensor */
} adc_light_kind_t;

#define ADC_LIGHT_PERIOD_MS 2000
#define ADC_LIGHT_SETTLE_MS 5               /* a switched sensor's rail is on this long before the reads; ALS-PT19 rises in 0.11 ms */
#define ADC_LIGHT_READS 8                   /* averaged: the ESP32 ADC is noisy */
#define ADC_LIGHT_READS_MIN 4               /* fewer good reads (ADC2 lent to Wi-Fi) and the last value stays */
#define ADC_LIGHT_SUPPLY_MILLIVOLTS 3300
/* ALS-PT19's typical photocurrent: 15 uA at 100 lx (Everlight DLS-0000039 Rev.5, white fluorescent light); a part may read 3x low. */
#define ADC_LIGHT_NANOAMPERES_PER_LUX 150u
/* The photoresistor's 0 % and 100 %: a CdS cell in the dark and in bright room light; its own curve is unknown, so this is a scale. */
#define ADC_LIGHT_DARK_OHMS 1000000u
#define ADC_LIGHT_BRIGHT_OHMS 1000u

typedef struct {
    int pin, kind, load_ohms, pull_up_ohms, power, power_level;
} adc_light_config_t;

typedef struct {
    void *context;
    bool (*read_millivolts)(void *context, uint32_t *millivolts);   /* calibrated, at the pin */
    void (*power)(void *context, bool on);                         /* the sensor's rail; nothing for a sensor without one */
} adc_light_io_t;

typedef struct {
    adc_light_config_t config;
    bool powered;   /* the rail is on and the next step reads */
    reading_t *reading;   /* NULL when no source of its kind was free */
} adc_light_t;

/* The line's numbers as a sensor this build reads; false for none, a kind it does not know or a resistor a kind needs missing. */
bool adc_light_config(const int fields[ADC_LIGHT_FIELDS], adc_light_config_t *config);
/* The reading key the kind reports. */
const reading_kind_t *adc_light_key(const adc_light_config_t *config);
/* `millivolts` at the pin as the kind's reading: lux in hundredths, or a percent 0-100. */
int32_t adc_light_value(const adc_light_config_t *config, uint32_t millivolts);
/* One step: a switched sensor's rail on, then the reads, the rail off and the value stored; milliseconds to the next step.
 * A step with too few good reads leaves the reading as it was. */
uint32_t adc_light_step(adc_light_t *light, const adc_light_io_t *io);

/* ESP only (adc_light_esp.c), in an image with CONFIG_PANEL_SENSOR_ADC_LIGHT, at boot: the sensor the stored line names, read every
 * ADC_LIGHT_PERIOD_MS on its own esp_timer; a power pin the line's `pwr=` (`power_enable`) holds at its level stays on. */
void adc_light_start(const int fields[ADC_LIGHT_FIELDS], const char *power_enable);
