/* @req OTA-17 - which part of an update manifest is this chip's image. No ESP-IDF here: the host tier compiles it. */
#pragma once

#include "cJSON.h"

/* The object holding this chip's version, url and images: manifest.chips.<chip> when present, else the manifest
 * itself when its `target` is absent or `chip`'s (every manifest before `chips` existed), else NULL. `*target`
 * is the chip that object is for, NULL when the manifest names none. A NULL `chip` takes the manifest as is. */
const cJSON *ota_manifest_offer(const cJSON *manifest, const char *chip, const char **target);
