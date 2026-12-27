/* @req DEV-67. A value is one word and the list only grows, so a reader on another task never sees half a store. */
#include "reading.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Each kind is its own object, so the linker drops the ones no driver in the image names. */
const reading_kind_t READING_TEMPERATURE = {"%c\"temp_c%s\":%s%d.%02d", NULL, 100};
const reading_kind_t READING_HUMIDITY = {"%c\"rh%s\":%s%d.%02d", NULL, 100};
const reading_kind_t READING_ILLUMINANCE = {"%c\"lux%s\":%s%d.%02d", NULL, 100};
const reading_kind_t READING_PRESSURE = {"%c\"hpa%s\":%s%d.%02d", NULL, 100};
const reading_kind_t READING_LIGHT_PERCENT = {"%c\"light_pct%s\":%s%d", NULL, 1};
const reading_kind_t READING_CARBON_DIOXIDE = {"%c\"co2_ppm%s\":%s%d", NULL, 1};
const reading_kind_t READING_VOC_INDEX = {"%c\"voc_index%s\":%s%d", NULL, 1};
const reading_kind_t READING_DISTANCE = {"%c\"distance_cm%s\":%s%d", NULL, 1};

static const char FLAGS[2][20] = {"false", "true"};
const reading_kind_t READING_PRESENCE = {"%c\"presence%s\":%s", FLAGS, 1};
const reading_kind_t READING_MOVED = {"%c\"moved%s\":%s", FLAGS, 1};

static const char ORIENTATIONS[READING_ORIENTATIONS][20] = {
    "\"portrait\"", "\"landscape\"", "\"portrait_flipped\"", "\"landscape_flipped\"", "\"face_up\"", "\"face_down\"",
};
const reading_kind_t READING_ORIENTATION = {"%c\"orientation%s\":%s", ORIENTATIONS, 1};

static const char SUFFIX[READING_SOURCES][3] = {"", "_2", "_3", "_4"};

static reading_t *s_readings;

/* @req DEV-70: a source is taken by compare-and-swap, so a plugin, a part driver and a co-processor's reader task may claim at once. */
reading_t *reading_claim(const reading_kind_t *kind)
{
    reading_t *made = NULL;
    for (;;) {
        uint8_t source = 0;
        reading_t **link = &s_readings, *reading;
        while ((reading = __atomic_load_n(link, __ATOMIC_ACQUIRE)) && (reading->kind != kind || reading->held)) {
            if (reading->kind == kind && ++source == READING_SOURCES) {
                free(made);
                return NULL;
            }
            link = &reading->next;
        }
        bool expected = false;
        if (reading && __atomic_compare_exchange_n(&reading->held, &expected, true, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            free(made);
            reading->source = source;
            reading->value = READING_NONE;
            return reading;
        }
        if (!reading) {
            if (!made && !(made = calloc(1, sizeof *made))) {
                return NULL;
            }
            *made = (reading_t) {.kind = kind, .value = READING_NONE, .source = source, .held = true};
            reading_t *empty = NULL;   /* linked last: a reader sees it whole */
            if (__atomic_compare_exchange_n(link, &empty, made, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
                return made;
            }
        }
    }
}

void reading_store(reading_t *reading, int32_t value)
{
    if (reading) {
        reading->value = value;
    }
}

void reading_release(reading_t *reading)
{
    if (reading) {
        reading->value = READING_NONE;
        reading->held = false;
    }
}

bool reading_env_json(char *out, size_t size)
{
    static bool said;
    size_t length = 0;
    for (const reading_t *reading = s_readings; reading; reading = reading->next) {
        int32_t value = reading->value;
        if (value == READING_NONE || !reading->held) {   /* a step that outran its detach may still store */
            continue;
        }
        const reading_kind_t *kind = reading->kind;
        int magnitude = abs((int) value), divisor = (int) kind->divisor;
        const char *word = kind->words ? kind->words[value] : value < 0 ? "-" : "";
        length += (size_t) snprintf(out + length, size - length, kind->format, length ? ',' : '{', SUFFIX[reading->source], word, magnitude / divisor,
                                    magnitude % divisor);
        if (length + 2 > size) {
            return false;
        }
        said = true;
    }
    if (said) {
        strcpy(out + length, length ? "}" : "{}");
    }
    return said;
}
