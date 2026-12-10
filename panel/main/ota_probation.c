/* @req OTA-4 @req OTA-2 @req PWR-5 @req OTA-20 @req OTA-21 */
#include "ota_probation.h"

#include <string.h>

#include "crash_report.h"

ota_probation_t ota_probation_verdict(uint32_t loop_ms, bool has_credentials, bool origin_answered, bool broker_seen)
{
    if (loop_ms < OTA_PROBATION_MINIMUM_MS) return OTA_PROBATION_WAIT;
    if (!has_credentials || origin_answered || broker_seen) return OTA_PROBATION_CONFIRM;
    return loop_ms >= OTA_PROBATION_DEADLINE_MS ? OTA_PROBATION_ROLL_BACK : OTA_PROBATION_WAIT;
}

uint8_t ota_tries_after(const char *tried, uint8_t count, const char *version)
{
    if (strcmp(tried, version)) return 1;
    return count < UINT8_MAX ? (uint8_t) (count + 1) : count;
}

uint8_t ota_crashes_after(uint8_t count, esp_reset_reason_t why)
{
    return reset_was_fault(why) && count < UINT8_MAX ? (uint8_t) (count + 1) : count;
}

bool ota_crash_loop(uint8_t count)
{
    return count >= OTA_CRASHES_MAX;
}

bool ota_tries_spent(uint8_t count)
{
    return count > OTA_TRIES_MAX;
}
