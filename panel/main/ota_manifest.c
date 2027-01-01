/* @req OTA-17 @req PLG-133 */
#include "ota_manifest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json_pick.h"
#include "store_url.h"

/* An offer's members, at the top level or below chips.<chip>. */
enum { VERSION, URL, TABLE, IMAGES, IMAGE, DIGEST, IMAGE_URL, MEMBERS };
static const char *const MEMBER_PATHS[MEMBERS] = {
    ".version", ".url", ".table", ".images", ".images[]", ".images[].digest", ".images[].url",
};

/* Path indices; the chip's come last, so a read with no chip passes the first CHIP of them. */
enum { APP, TARGET, CHIPS, TOP_OFFER, CHIP = TOP_OFFER + MEMBERS, CHIP_OFFER, PATHS = CHIP_OFFER + MEMBERS };

typedef struct {
    ota_manifest_t manifest;   /* first, so a manifest pointer is the reading's */
    const char *paths[PATHS];
    char chip_paths[];         /* `.chips["<chip>"]` and its members, `stride` bytes each */
} reading_t;

/* The offer's first OTA_MANIFEST_IMAGES `images` entries. */
static void read_images(ota_manifest_t *manifest, size_t base)
{
    const struct json_pick *pick = manifest->pick;
    json_stream_kind_t kind;
    if (json_pick_has(pick, base + IMAGES, &kind) && kind == JSON_STREAM_OBJECT) {
        manifest->image_count = 1;   /* digests[0] stays NULL: a keyed panel finds no image in it */
        return;
    }
    int count = 0;
    for (size_t index = 0; index < json_pick_count(pick) && count < OTA_MANIFEST_IMAGES; index++) {
        if (json_pick_path(pick, index) == base + IMAGE) {
            manifest->digests[count] = json_pick_within(pick, index, base + DIGEST, JSON_STREAM_STRING);
            manifest->urls[count++] = json_pick_within(pick, index, base + IMAGE_URL, JSON_STREAM_STRING);
        }
    }
    manifest->image_count = count;
}

static void read_offer(ota_manifest_t *manifest, const char *chip)
{
    const struct json_pick *pick = manifest->pick;
    json_stream_kind_t kind;
    bool own = chip && json_pick_has(pick, CHIP, &kind) && kind == JSON_STREAM_OBJECT;
    size_t base = own ? CHIP_OFFER : TOP_OFFER;
    manifest->app = json_pick_first(pick, APP, JSON_STREAM_STRING);
    manifest->target = own ? chip : json_pick_first(pick, TARGET, JSON_STREAM_STRING);
    manifest->offered = own || store_target_ok(manifest->target, chip);
    if (manifest->offered) {
        manifest->version = json_pick_first(pick, base + VERSION, JSON_STREAM_STRING);
        manifest->url = json_pick_first(pick, base + URL, JSON_STREAM_STRING);
        manifest->table = json_pick_first(pick, base + TABLE, JSON_STREAM_STRING);
        read_images(manifest, base);
    }
}

ota_manifest_t *ota_manifest_read(const char *body, size_t length, const char *chip)
{
    size_t stride = chip ? strlen(".chips[\"\"]") + strlen(chip) + strlen(".images[].digest") + 1 : 0;
    reading_t *reading = body ? calloc(1, sizeof *reading + (MEMBERS + 1) * stride) : NULL;
    if (!reading) {
        return NULL;
    }
    reading->paths[APP] = ".app";
    reading->paths[TARGET] = ".target";
    reading->paths[CHIPS] = ".chips";
    for (size_t member = 0; member < MEMBERS; member++) {
        reading->paths[TOP_OFFER + member] = MEMBER_PATHS[member];
    }
    for (size_t slot = 0; chip && slot <= MEMBERS; slot++) {
        char *path = reading->chip_paths + slot * stride;
        snprintf(path, stride, ".chips[\"%s\"]%s", chip, slot ? MEMBER_PATHS[slot - 1] : "");
        reading->paths[CHIP + slot] = path;
    }
    ota_manifest_t *manifest = &reading->manifest;
    manifest->pick = json_pick_read(reading->paths, chip ? PATHS : CHIP, body, strnlen(body, length));
    if (!manifest->pick) {
        free(reading);
        return NULL;
    }
    read_offer(manifest, chip);
    return manifest;
}

void ota_manifest_close(ota_manifest_t *manifest)
{
    if (manifest) {
        json_pick_close(manifest->pick);
        free(manifest);
    }
}
