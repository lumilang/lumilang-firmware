/* @req OTA-17 */
#include "ota_manifest.h"

#include "store_url.h"

const cJSON *ota_manifest_offer(const cJSON *manifest, const char *chip, const char **target)
{
    const cJSON *entry = chip ? cJSON_GetObjectItem(cJSON_GetObjectItem(manifest, "chips"), chip) : NULL;
    if (cJSON_IsObject(entry)) {
        *target = chip;
        return entry;
    }
    *target = cJSON_GetStringValue(cJSON_GetObjectItem(manifest, "target"));
    return store_target_ok(*target, chip) ? manifest : NULL;
}
