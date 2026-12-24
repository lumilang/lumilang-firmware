#pragma once
/* @req DEV-67. What the temperature and humidity drivers (AHT20, AHT30, SHT4x) share: the end of a sample, failed or good. */
#include <stdbool.h>
#include <stdint.h>

#include "sensor_driver.h"

enum { CLIMATE_STAGE_IDLE, CLIMATE_PERIOD_MS = 60000 };   /* every driver's first stage; one sample a minute */

typedef struct {
    uint8_t stage, misses;
    bool answered;   /* the chip answered since it was opened: a part that never did is not fitted, and is only probed */
} climate_state_t;

/* Powers the part down, counts the miss and drops both readings at the second in a row, so a dead sensor goes quiet; logs the
 * first misses only. The delay to the next sample. */
uint32_t climate_miss(sensor_part_t *sensor, climate_state_t *climate, const char *why);
/* Powers the part down and stores both readings, temperature first (every driver's reading order). The delay to the next sample. */
uint32_t climate_store(sensor_part_t *sensor, climate_state_t *climate, int16_t temperature, uint16_t humidity);
