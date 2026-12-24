/* @req DEV-67. The Sensirion humidity sensors, one cycle for three families: power the rail if there is one, wake the chip if it
 * sleeps (SHTC3), ask for one measurement, read its six bytes, put it back to sleep, power it off. The CRCs tell the chip from
 * whatever else answers at its address. Commands and timings: the SHT4x, SHT3x-DIS and SHTC3 datasheets. */

#include "climate.h"
#include "sht4x.h"

enum { STAGE_IDLE = CLIMATE_STAGE_IDLE, STAGE_WARM, STAGE_AWAKE, STAGE_CONVERT };
enum { WARM_MS = 2, WAKE_MS = 1 };   /* power-up at most 1 ms (SHTC3 240 us); SHTC3 wake-up 240 us */

typedef struct {
    sensirion_scale_t scale;
    uint8_t measure[2], measure_size;
    uint8_t convert_ms;
    bool sleeps;   /* SHTC3: woken before the command, put to sleep after the read */
} family_t;

static const uint8_t WAKE[2] = {0x35, 0x17}, SLEEP[2] = {0xB0, 0x98};

/* The first step finds out whether the chip answers: it is powered only then. */
static bool family_open(sensor_part_t *sensor, void *state)
{
    (void) sensor;
    (void) state;
    return true;
}

static uint32_t step(sensor_part_t *sensor, climate_state_t *climate, const family_t *family)
{
    if (climate->stage == STAGE_IDLE) {
        sensor_rail_switch(sensor, true);
        climate->stage = STAGE_WARM;
        return WARM_MS;
    }
    if (climate->stage == STAGE_WARM && family->sleeps) {
        climate->stage = STAGE_AWAKE;
        return i2c_part_transfer(sensor->part, WAKE, 2, NULL, 0) ? WAKE_MS : climate_miss(sensor, climate, "no answer");
    }
    if (climate->stage != STAGE_CONVERT) {
        if (!i2c_part_transfer(sensor->part, family->measure, family->measure_size, NULL, 0)) {
            return climate_miss(sensor, climate, "no answer");
        }
        climate->answered = true;
        climate->stage = STAGE_CONVERT;
        return family->convert_ms;
    }
    uint8_t frame[6];
    int16_t temperature;
    uint16_t humidity;
    bool read = i2c_part_transfer(sensor->part, NULL, 0, frame, 6);
    if (family->sleeps) {
        i2c_part_transfer(sensor->part, SLEEP, 2, NULL, 0);   /* after a bad frame too; a refused sleep costs current, not the sample */
    }
    if (!read || !sensirion_decode(frame, &family->scale, &temperature, &humidity)) {
        return climate_miss(sensor, climate, "bad frame");
    }
    return climate_store(sensor, climate, temperature, humidity);
}

/* High repeatability, at most 8.3 ms. */
static const family_t SHT4X = {{65535, 12500, 600}, {0xFD}, 1, 10, false};
/* Single shot, high repeatability, no clock stretching: at most 15.5 ms. */
static const family_t SHT3X = {{65535, 10000, 0}, {0x24, 0x00}, 2, 16, false};
/* Normal mode, temperature first, no clock stretching: at most 12.1 ms. */
static const family_t SHTC3 = {{65536, 10000, 0}, {0x78, 0x66}, 2, 13, true};

static uint32_t sht4x_step(sensor_part_t *sensor, void *state) { return step(sensor, state, &SHT4X); }
static uint32_t sht3x_step(sensor_part_t *sensor, void *state) { return step(sensor, state, &SHT3X); }
static uint32_t shtc3_step(sensor_part_t *sensor, void *state) { return step(sensor, state, &SHTC3); }

const sensor_driver_t SHT4X_DRIVER = {
    BOARD_IO_PART_SHT4X, sizeof(climate_state_t), {&READING_TEMPERATURE, &READING_HUMIDITY}, family_open, sht4x_step,
};
const sensor_driver_t SHT3X_DRIVER = {
    BOARD_IO_PART_SHT3X, sizeof(climate_state_t), {&READING_TEMPERATURE, &READING_HUMIDITY}, family_open, sht3x_step,
};
const sensor_driver_t SHTC3_DRIVER = {
    BOARD_IO_PART_SHTC3, sizeof(climate_state_t), {&READING_TEMPERATURE, &READING_HUMIDITY}, family_open, shtc3_step,
};
