#pragma once
/*
 * The VEML7700 a `part=` entry names (DEV-51): ambient light in lux over an I2C callback, the gain stepped so a dark room
 * and direct sun both read, the non-linearity above 1000 lx corrected. Pure logic, no IDF, as power_monitor.h:
 * panel/test/test_light_sensor.c asks it with a fake chip. Register facts are Vishay's datasheet 84286; the resolutions
 * and the correction are its application note 84323.
 * @req DEV-51 @req HW-172
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LIGHT_SENSOR_REGISTER_CONFIGURATION 0x00   /* ALS_GAIN 12..11, ALS_IT 9..6, ALS_SD 0 */
#define LIGHT_SENSOR_REGISTER_LIGHT 0x04           /* ALS: counts at the configured gain and integration time */
#define LIGHT_SENSOR_REGISTER_IDENTITY 0x07        /* low byte LIGHT_SENSOR_IDENTITY */
#define LIGHT_SENSOR_IDENTITY 0x81
#define LIGHT_SENSOR_GAIN_STEPS 4                  /* x2, x1, x1/4, x1/8 at 100 ms: most sensitive first */
#define LIGHT_SENSOR_START_STEP 2                  /* x1/4: one step from both ends of an indoor range */
#define LIGHT_SENSOR_FAILURES_MAX 2                /* failed reads in a row that drop the reading */
#define LIGHT_SENSOR_NONE UINT32_MAX               /* no reading, as light_sensor_lux() answers */

typedef struct {
    void *context;
    bool (*read_register)(void *context, uint8_t register_index, uint16_t *value);   /* the word, low byte first on the bus */
    bool (*write_register)(void *context, uint8_t register_index, uint16_t value);
} light_sensor_io_t;

typedef struct {
    bool started;
    uint8_t gain_step;    /* index into the gain table, 0 most sensitive */
    bool settling;        /* the gain changed: the next count was integrated partly at the old one */
    uint8_t failures;
    uint32_t centilux;    /* the last reading, LIGHT_SENSOR_NONE while there is none: one word, so another task reads it whole */
} light_sensor_t;

/* ALS_CONF for `gain_step`: its gain, 100 ms integration, powered on. */
uint16_t light_sensor_configuration(int gain_step);
/* Hundredths of a lux for `count` at `gain_step`: exact up to 1000 lx, corrected above in 32-bit integers, within 0.012 % of the datasheet's formula. */
uint32_t light_sensor_centilux(uint16_t count, int gain_step);
/* The step the next count is read at: coarser near saturation and where x2 and x1 stop being linear, finer for a dim count. */
int light_sensor_next_step(uint16_t count, int gain_step);

/* The VEML7700, started once it answers its identity and takes the configuration; false and not started otherwise. */
bool light_sensor_start(light_sensor_t *sensor, const light_sensor_io_t *io);
/* One read of the count; false while there is no reading: before the first good read, while a new gain settles, and after
 * LIGHT_SENSOR_FAILURES_MAX failed reads in a row (one keeps the last). */
bool light_sensor_sample(light_sensor_t *sensor, const light_sensor_io_t *io);

/* up/env's object in `out`: `climate` says it already holds the climate members' object, and `lux` joins it, or stands alone, when
 * `centilux` is not LIGHT_SENSOR_NONE; false when there is neither or it does not fit. */
bool light_sensor_env_json(char *out, size_t size, bool climate, uint32_t centilux);

/* ESP only: starts the VEML7700 `parts` names on the touch pair and samples it every two seconds; close stops it and frees
 * what open took (part_attach.c). Neither from the timer task. */
void light_sensor_open(const char *parts, int touch_sda, int touch_scl);
void light_sensor_close(void);
/* The last reading in hundredths of a lux, or LIGHT_SENSOR_NONE; any task. */
uint32_t light_sensor_lux(void);
