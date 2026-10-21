/* @req OTA-4 @req OTA-2 @req PWR-5 */
#include "ota_probation.h"

#include <string.h>

ota_probation_t ota_probation_verdict(uint32_t loop_ms, bool has_credentials, bool origin_answered)
{
    if (loop_ms < OTA_PROBATION_MINIMUM_MS) return OTA_PROBATION_WAIT;
    if (!has_credentials || origin_answered) return OTA_PROBATION_CONFIRM;
    return loop_ms >= OTA_PROBATION_DEADLINE_MS ? OTA_PROBATION_ROLL_BACK : OTA_PROBATION_WAIT;
}

uint8_t ota_tries_after(const char *tried, uint8_t count, const char *version)
{
    if (strcmp(tried, version)) return 1;
    return count < UINT8_MAX ? (uint8_t) (count + 1) : count;
}

bool ota_tries_spent(uint8_t count)
{
    return count > OTA_TRIES_MAX;
}
