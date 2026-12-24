#pragma once
/* @req DEV-67. The readings a panel reports on up/env, one list for every sensor: a driver claims a reading of its kind, stores
 * each value in one word, and ctrl_env() writes the object from the list. IDF-free, so plain cc tests it. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One kind of reading: how up/env writes it. The format takes the separator, the source's suffix, the value's word or minus
 * sign, and the value over and modulo `divisor`. An image links only the kinds its drivers name. */
typedef struct {
    char format[24];
    const char (*words)[20];   /* the JSON a value stands for by its index, or NULL for a number */
    int32_t divisor;           /* 100 for a value kept in hundredths */
} reading_kind_t;

/* requirements/DEV-67.md holds each key's unit and the integration's table follows it. */
extern const reading_kind_t READING_TEMPERATURE, READING_HUMIDITY, READING_ILLUMINANCE, READING_PRESSURE;   /* hundredths of C, %, lx, hPa */
extern const reading_kind_t READING_LIGHT_PERCENT, READING_CARBON_DIOXIDE, READING_VOC_INDEX, READING_DISTANCE;   /* whole; cm */
extern const reading_kind_t READING_PRESENCE, READING_MOVED;                                                /* 0 or 1 */
extern const reading_kind_t READING_ORIENTATION;                                                            /* a reading_orientation_t */

/* The orientations READING_ORIENTATION stores, as up/env names them. */
typedef enum {
    READING_PORTRAIT, READING_LANDSCAPE, READING_PORTRAIT_FLIPPED, READING_LANDSCAPE_FLIPPED, READING_FACE_UP, READING_FACE_DOWN,
    READING_ORIENTATIONS
} reading_orientation_t;

#define READING_SOURCES 4        /* a kind's, up to up/env's `<key>_4`; a part or a plugin claims one of a kind */
#define READING_NONE INT32_MIN   /* no value yet, or none since its sensor failed */

/* One source of a kind; never freed, so a reader on another task may hold it. */
typedef struct reading {
    const reading_kind_t *kind;
    struct reading *next;
    volatile int32_t value;
    uint8_t source;   /* 0 is up/env's `<key>`, 1 its `<key>_2` */
    volatile bool held;
} reading_t;

/* The first free source of `kind`, made when every one is held; NULL past READING_SOURCES or without memory. Boot, setup or UI task. A board without a
 * sensor holds a pointer. */
reading_t *reading_claim(const reading_kind_t *kind);
/* Any task; NULL, a claim that failed, is ignored. */
void reading_store(reading_t *reading, int32_t value);
/* Gives back what reading_claim() gave; its source number is the next claim's of that kind. */
void reading_release(reading_t *reading);

/* up/env's object, {"temp_c":22.41,"rh":41.20,"lux":12.00}: every reading with a value, `{}` once the last of them went, so a
 * retained value does not outlive its sensor; false before the first one and when it does not fit. Any task. */
bool reading_env_json(char *out, size_t size);
