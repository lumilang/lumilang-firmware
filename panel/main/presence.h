#pragma once
/* @req DEV-71. A presence sensor on a GPIO, such as a PIR module's output: the wake= row of class presence names its pin,
 * active level, pull and what sensing someone does to the display. up/env's `presence` is true from the first motion until
 * PRESENCE_HOLD_MS without one. A socket with nothing plugged in reads as nobody there, so the reading says a sensor is
 * configured, never that one answers. IDF-free, so plain cc tests it. */
#include <stdbool.h>
#include <stdint.h>

#include "gesture.h"
#include "reading.h"
#include "wake_source.h"

#define PRESENCE_HOLD_MS 60000u   /* a PIR holds its output about 2 s after the last motion; a person sitting still moves less often */

enum { PRESENCE_CHANGED = 1, PRESENCE_ARRIVED = 2, PRESENCE_SENSED = 4 };   /* presence_step()'s bits */

typedef struct {
    int16_t pin;
    uint8_t active_level;   /* WAKE_LEVEL_LOW, else high */
    uint8_t pull;           /* wake_pull_t */
    wake_action_t action;   /* what sensing someone does to a dark display */
    reading_t *reading;
    bool present, was_sensed;
    uint32_t seen_ms;
} presence_t;

/* The first presence row of `wake` (the setup line's wake=); false when it has none or is not whole. */
bool presence_find(const char *wake, presence_t *presence);
/* Claims the reading slot and stores what the sensor's output says now. */
void presence_start(presence_t *presence, bool sensed, uint32_t ms);
/* One pass: `sensed` is the output at its active level now, `edge` an active edge latched since the last pass. PRESENCE_* bits:
 * up/env's value changed, someone arrived (an edge, or sensed after a pass that was not), someone is sensed. */
unsigned presence_step(presence_t *presence, bool sensed, bool edge, uint32_t ms);
/* An arrival is a wake source event, lighting a dark display when the row says display_on; someone still sensed keeps a lit
 * display lit and never lights a dark one, so a display put out while someone moves stays out until the next arrival. */
void presence_wake(wake_t *machine, unsigned step, wake_action_t declared, uint32_t ms);

/* ESP only (presence_sensor_esp.c), in an image with CONFIG_PANEL_SENSOR_PRESENCE: one pass on the UI task; nothing without a
 * presence row. */
void presence_sensor_service(wake_t *machine, uint32_t ms);
