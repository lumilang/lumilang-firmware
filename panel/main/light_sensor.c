/* @req DEV-51 @req HW-172. The VEML7700's count to lux and the gain it is read at; light_sensor_esp.c is the bus. */
#include "light_sensor.h"

#include <stdio.h>
#include <string.h>

#define DIM_COUNT 100                   /* below it one step finer */
#define UNITS_PER_CENTILUX 100u         /* the working unit is 100 microlux: each resolution below is a whole number of them */
#define CORRECTED_FROM_UNITS 10000000u  /* the correction starts above 1000 lx */
#define SCALED_LIMIT_UNITS (1u << 28)   /* 26.8 klx: the corrected reading is past MAXIMUM_CENTILUX from 23.0 klx on */
#define MAXIMUM_CENTILUX 12000000u      /* 120 klx, the datasheet's range: the correction runs away beyond it */

/* Most sensitive first: ALS_CONF (the gain's ALS_GAIN code, 100 ms, on), the resolution a count at 100 ms in 100 microlux (84323, table 1),
 * and the count above which the next one is read a step coarser: 10000 near saturation, a count of 100 lx where x2 and x1 stop being linear. */
static const struct {
    uint16_t configuration;
    uint16_t units_per_count;
    uint16_t coarser_above;
} GAIN[LIGHT_SENSOR_GAIN_STEPS] = {
    {0x0800, 336, 2976},    /* x2 */
    {0x0000, 672, 1488},    /* x1 */
    {0x1800, 2688, 10000},  /* x1/4 */
    {0x1000, 5376, 65535},  /* x1/8: the coarsest */
};

/* 84323's lx = x * (1.0023 + 8.1488e-5 x - 9.3924e-9 x^2 + 6.0135e-13 x^3): the factor's Horner terms in x / 13421.7728 lx, times 2^14. */
static const int16_t CORRECTION[4] = { 16422, 17919, -27721, 23822 };
#define CORRECTION_BITS 14

#define STEP_MASK (LIGHT_SENSOR_GAIN_STEPS - 1)   /* a power of two, so a step outside the table wraps into it */

uint16_t light_sensor_configuration(int gain_step)
{
    return GAIN[gain_step & STEP_MASK].configuration;
}

uint32_t light_sensor_centilux(uint16_t count, int gain_step)
{
    uint32_t units = count * (uint32_t) GAIN[gain_step & STEP_MASK].units_per_count;   /* at most 65535 * 5376 */
    if (units >= SCALED_LIMIT_UNITS) return MAXIMUM_CENTILUX;
    uint32_t centilux = (units + UNITS_PER_CENTILUX / 2) / UNITS_PER_CENTILUX;
    if (units > CORRECTED_FROM_UNITS) {
        int32_t scaled = (int32_t) ((units + (1u << 12)) >> 13);   /* units / 2^27 as a 2.14 fraction */
        int32_t factor = CORRECTION[3];
        for (int term = 2; term >= 0; term--) factor = CORRECTION[term] + ((factor * scaled) >> CORRECTION_BITS);
        centilux = (((centilux >> 11) * (uint32_t) factor) >> 3) + (((centilux & 0x7FF) * (uint32_t) factor) >> CORRECTION_BITS);   /* two products, each inside 32 bits */
    }
    return centilux >= MAXIMUM_CENTILUX ? MAXIMUM_CENTILUX : centilux;
}

int light_sensor_next_step(uint16_t count, int gain_step)
{
    gain_step &= STEP_MASK;
    if (count > GAIN[gain_step].coarser_above) return gain_step + 1;
    return count < DIM_COUNT && gain_step > 0 ? gain_step - 1 : gain_step;
}

bool light_sensor_start(light_sensor_t *sensor, const light_sensor_io_t *io)
{
    uint16_t identity;
    *sensor = (light_sensor_t) { .gain_step = LIGHT_SENSOR_START_STEP, .settling = true, .centilux = LIGHT_SENSOR_NONE };   /* the first count needs a whole integration at this gain */
    sensor->started = io->read_register(io->context, LIGHT_SENSOR_REGISTER_IDENTITY, &identity) && (identity & 0xFF) == LIGHT_SENSOR_IDENTITY
        && io->write_register(io->context, LIGHT_SENSOR_REGISTER_CONFIGURATION, light_sensor_configuration(sensor->gain_step));
    return sensor->started;
}

bool light_sensor_sample(light_sensor_t *sensor, const light_sensor_io_t *io)
{
    uint16_t count;
    if (!sensor->started) return false;
    if (!io->read_register(io->context, LIGHT_SENSOR_REGISTER_LIGHT, &count)) {
        if (++sensor->failures >= LIGHT_SENSOR_FAILURES_MAX) sensor->centilux = LIGHT_SENSOR_NONE;
    } else if (sensor->failures = 0, sensor->settling) {
        sensor->settling = false;
    } else {
        sensor->centilux = light_sensor_centilux(count, sensor->gain_step);
        int next = light_sensor_next_step(count, sensor->gain_step);
        if (next != sensor->gain_step && io->write_register(io->context, LIGHT_SENSOR_REGISTER_CONFIGURATION, light_sensor_configuration(next))) {
            sensor->gain_step = (uint8_t) next;
            sensor->settling = true;
        }
    }
    return sensor->centilux != LIGHT_SENSOR_NONE;
}

bool light_sensor_env_json(char *out, size_t size, bool climate, uint32_t centilux)
{
    size_t length = climate ? strlen(out) - 1 : 0;   /* the members, without the closing brace */
    if (centilux == LIGHT_SENSOR_NONE) return climate;
    out[length++] = climate ? ',' : '{';
    int written = snprintf(out + length, size - length, "\"lux\":%lu.%02lu}", (unsigned long) (centilux / 100), (unsigned long) (centilux % 100));
    return written > 0 && (size_t) written < size - length;
}
