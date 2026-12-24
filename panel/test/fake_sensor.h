/* One sensor instance and its power rail, for the tests that step a sensor driver over a fake bus. */
#pragma once

#include "sensor_driver.h"

static bool s_rail;
static sensor_part_t s_part = {NULL, {NULL, NULL}};
static uint8_t s_state[8];

void sensor_rail_switch(sensor_part_t *sensor, bool on)
{
    (void) sensor;
    s_rail = on;
}
