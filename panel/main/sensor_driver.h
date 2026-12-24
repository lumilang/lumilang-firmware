#pragma once
/* @req DEV-67. One interface for every sensor chip a `part=` entry names: open it, then step it on one esp_timer chain, each step
 * saying how long until the next, and store what it reads into its readings. sensor_attach.c owns the bus, the rail, the
 * timer and the close; a driver keeps only its chip's logic. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "i2c_part.h"
#include "reading.h"

#define SENSOR_READINGS_MAX 2

typedef struct {
    void *part;                                 /* the i2c_part_t its calls take */
    reading_t *readings[SENSOR_READINGS_MAX];   /* in the driver's order; NULL past the last */
} sensor_part_t;

typedef struct {
    uint8_t chip;                                       /* board_io_part_chip_t */
    uint8_t state_size;
    const reading_kind_t *kinds[SENSOR_READINGS_MAX];   /* NULL past the last */
    bool (*open)(sensor_part_t *sensor, void *state);       /* `state` zeroed; false when the chip does not answer as itself */
    uint32_t (*step)(sensor_part_t *sensor, void *state);   /* milliseconds to the next step */
} sensor_driver_t;

/* sensor_attach.c, only for a sensor a board carries: its rail switched; nothing for a part without one. */
void sensor_rail_switch(sensor_part_t *sensor, bool on);

extern const sensor_driver_t AHT20_DRIVER, AHT30_DRIVER;   /* aht20.c: temperature and humidity */
extern const sensor_driver_t SHT4X_DRIVER, SHT3X_DRIVER, SHTC3_DRIVER;   /* sht4x.c: temperature and humidity */
extern const sensor_driver_t LIGHT_SENSOR_DRIVER;   /* light_sensor.c: the VEML7700's illuminance */
