/* @req DEV-69 @req DEV-67. A light sensor's volts to its reading; adc_light_esp.c is the ADC. */
#include "adc_light.h"

#define LOG2_FRACTION_BITS 8
#define PERCENT_SCALE_LOG2 2551   /* log2(ADC_LIGHT_DARK_OHMS / ADC_LIGHT_BRIGHT_OHMS) = log2(1000), in 1/256 */

bool adc_light_config(const int fields[ADC_LIGHT_FIELDS], adc_light_config_t *config)
{
    *config = (adc_light_config_t) { fields[ADC_LIGHT_PIN], fields[ADC_LIGHT_KIND], fields[ADC_LIGHT_LOAD_OHMS], fields[ADC_LIGHT_PULL_UP_OHMS],
                                     fields[ADC_LIGHT_POWER], fields[ADC_LIGHT_POWER_LEVEL] };
    if (config->power < 0 || (config->power_level != 0 && config->power_level != 1)) config->power = -1;
    if (config->pin < 0 || config->pin == config->power) return false;
    if (config->kind == ADC_LIGHT_PHOTOTRANSISTOR) return config->load_ohms > 0;
    return config->kind == ADC_LIGHT_PHOTORESISTOR && config->pull_up_ohms > 0;
}

const reading_kind_t *adc_light_key(const adc_light_config_t *config)
{
    return config->kind == ADC_LIGHT_PHOTOTRANSISTOR ? &READING_ILLUMINANCE : &READING_LIGHT_PERCENT;
}

/* log2(value) in 1/256, value at least 1: the bit length, then the fraction by repeated squaring. */
static int32_t log2_fixed(uint32_t value)
{
    int32_t whole = 31 - __builtin_clz(value);
    uint64_t mantissa = whole >= 16 ? value >> (whole - 16) : (uint64_t) value << (16 - whole);   /* 1.16 fixed point, in [1, 2) */
    int32_t fraction = 0;
    for (int bit = LOG2_FRACTION_BITS - 1; bit >= 0; bit--) {
        mantissa = (mantissa * mantissa) >> 16;
        if (mantissa >= 2u << 16) {
            mantissa >>= 1;
            fraction |= 1 << bit;
        }
    }
    return whole << LOG2_FRACTION_BITS | fraction;
}

int32_t adc_light_value(const adc_light_config_t *config, uint32_t millivolts)
{
    if (config->kind == ADC_LIGHT_PHOTOTRANSISTOR) {
        /* I = V / R; lux = I / ADC_LIGHT_NANOAMPERES_PER_LUX: centilux = mV * 1e6 * 100 / (R * nA per lux), in 64 bits. */
        uint64_t centilux = (uint64_t) millivolts * 100000000u / ((uint64_t) config->load_ohms * ADC_LIGHT_NANOAMPERES_PER_LUX);
        return centilux > INT32_MAX ? INT32_MAX : (int32_t) centilux;
    }
    if (millivolts >= ADC_LIGHT_SUPPLY_MILLIVOLTS) return 0;
    /* The leg to ground, from the divider: R_up * V / (Vs - V); then the sensor alone, with the load beside it taken out. */
    uint64_t ground_ohms = (uint64_t) config->pull_up_ohms * millivolts / (ADC_LIGHT_SUPPLY_MILLIVOLTS - millivolts);
    uint64_t sensor_ohms = ground_ohms;
    if (config->load_ohms > 0) {
        if (ground_ohms >= (uint64_t) config->load_ohms) return 0;   /* at or above the load alone: the sensor is open, dark */
        sensor_ohms = ground_ohms * (uint64_t) config->load_ohms / ((uint64_t) config->load_ohms - ground_ohms);
    }
    if (sensor_ohms >= ADC_LIGHT_DARK_OHMS) return 0;
    if (sensor_ohms <= ADC_LIGHT_BRIGHT_OHMS) return 100;
    int32_t above_dark = log2_fixed(ADC_LIGHT_DARK_OHMS) - log2_fixed((uint32_t) sensor_ohms);   /* the sensor's conductance on a log scale */
    return (above_dark * 100 + PERCENT_SCALE_LOG2 / 2) / PERCENT_SCALE_LOG2;
}

uint32_t adc_light_step(adc_light_t *light, const adc_light_io_t *io)
{
    if (light->config.power >= 0 && !light->powered) {
        io->power(io->context, true);
        light->powered = true;
        return ADC_LIGHT_SETTLE_MS;
    }
    uint32_t sum = 0, millivolts;
    int good = 0;
    for (int read = 0; read < ADC_LIGHT_READS; read++) {
        if (io->read_millivolts(io->context, &millivolts)) {
            sum += millivolts;
            good++;
        }
    }
    if (light->config.power >= 0) {
        io->power(io->context, false);
        light->powered = false;
    }
    if (good >= ADC_LIGHT_READS_MIN) reading_store(light->reading, adc_light_value(&light->config, (sum + (uint32_t) good / 2) / (uint32_t) good));
    return ADC_LIGHT_PERIOD_MS - (light->config.power >= 0 ? ADC_LIGHT_SETTLE_MS : 0);
}
