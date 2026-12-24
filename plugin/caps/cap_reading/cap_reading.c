/* @req PLG-184. A plugin's readings by up/env's key: each claims a reading of the panel's list (DEV-67) while it holds a value. */
#include "cap_reading.h"

#include <string.h>

#include "reading.h"

/* The keys a plugin may set, and the widest range a sensor of the kind reports. */
static const struct {
    char key[12];
    bool event;   /* reaches the server when it changes, not at the next health tick */
    const reading_kind_t *kind;
    int32_t minimum, maximum;
} KEYS[] = {
    {"temp_c", false, &READING_TEMPERATURE, -4000, 12500},    {"rh", false, &READING_HUMIDITY, 0, 10000},
    {"lux", false, &READING_ILLUMINANCE, 0, 12000000},        {"light_pct", false, &READING_LIGHT_PERCENT, 0, 100},
    {"hpa", false, &READING_PRESSURE, 30000, 110000},         {"co2_ppm", false, &READING_CARBON_DIOXIDE, 0, 40000},
    {"voc_index", false, &READING_VOC_INDEX, 1, 500},         {"presence", true, &READING_PRESENCE, 0, 1},
    {"moved", true, &READING_MOVED, 0, 1},                    {"distance_cm", false, &READING_DISTANCE, 0, 60000},
};
#define KEY_COUNT (sizeof KEYS / sizeof KEYS[0])

static reading_t *s_readings[KEY_COUNT];

/* The panel's: tells the transport that something it sends on change moved. Weak, so a set without the panel's core links. */
__attribute__((weak)) void panel_gesture_notify(void) {}

static int key_index(const char *key)
{
    for (size_t index = 0; key && index < KEY_COUNT; index++) {
        if (strcmp(KEYS[index].key, key) == 0) return (int) index;
    }
    return -1;
}

bool cap_reading_set(const char *key, int32_t value)
{
    int index = key_index(key);
    if (index < 0 || value < KEYS[index].minimum || value > KEYS[index].maximum) return false;
    if (!s_readings[index] && !(s_readings[index] = reading_claim(KEYS[index].kind))) return false;
    bool changed = s_readings[index]->value != value;
    reading_store(s_readings[index], value);
    if (KEYS[index].event && changed) panel_gesture_notify();
    return true;
}

bool cap_reading_clear(const char *key)
{
    int index = key_index(key);
    if (index < 0) return false;
    bool held = s_readings[index] != NULL;
    reading_release(s_readings[index]);
    s_readings[index] = NULL;
    if (KEYS[index].event && held) panel_gesture_notify();
    return true;
}
