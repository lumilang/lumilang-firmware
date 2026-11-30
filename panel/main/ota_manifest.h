/* @req OTA-17 @req PLG-133 - which part of an update manifest is this chip's image. No ESP-IDF here: the host tier compiles it. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define OTA_MANIFEST_IMAGES 4   /* the `images` entries a panel reads; any after these are ignored */

/* A manifest read for one chip. The offer is manifest.chips.<chip> when that is an object, else the manifest itself
 * when its `target` is absent or `chip`'s (every manifest before `chips` existed), else nothing. Each string is NULL
 * when its member is absent or not a string; a member named twice counts once, its first. */
typedef struct ota_manifest {
    const char *app;      /* the application the manifest publishes */
    const char *target;   /* the chip the offer is for, NULL when the manifest names none */
    bool offered;         /* false: no image here for this chip */
    const char *version, *url, *table;   /* the offer's */
    int image_count;      /* the offer's `images` entries kept, an object counting as one entry that names nothing */
    const char *digests[OTA_MANIFEST_IMAGES], *urls[OTA_MANIFEST_IMAGES];
    struct json_pick *pick;               /* holds every string above */
} ota_manifest_t;

/* `body` up to its NUL or `length`, whichever comes first, for `chip` (NULL takes the manifest as is). NULL when that
 * is no whole JSON document, or on no memory. Bytes after the document are ignored: a signature line is one. */
ota_manifest_t *ota_manifest_read(const char *body, size_t length, const char *chip);

void ota_manifest_close(ota_manifest_t *manifest);
