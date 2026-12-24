#pragma once
/* Capability `reading`: a plugin publishes a sensor reading (a PIR, a radar or an air sensor on the port the board lends
 * it, HW-58) under a key of one fixed table, and the panel sends it on up/env beside the board's own sensors, in the same list
 * (DEV-67): a key a board's sensor already holds goes out as `<key>_2`. Composing this capability defines PANEL_READINGS
 * build-wide, so a transport sends up/env at once when presence or moved changes; an image without it is unchanged. @req PLG-184 */
#include <stdbool.h>
#include <stdint.h>

/* Sets `key` to `value` in the key's unit: hundredths for temp_c (degC), rh (%), lux (lx) and hpa (hPa); a whole number
 * for light_pct (%), co2_ppm (ppm), voc_index (1-500) and distance_cm (cm, a presence radar's target); 0 or 1 for presence and
 * moved, which reach the server at once when they change. False for a key outside the table or a value outside its range, and the key keeps its reading.
 * UI task only (init, view, event, tick). */
bool cap_reading_set(const char *key, int32_t value);

/* Drops the reading for `key`, so up/env no longer carries it (a sensor that stopped answering); false for an unknown key. */
bool cap_reading_clear(const char *key);
