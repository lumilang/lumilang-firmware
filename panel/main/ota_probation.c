/* @req OTA-4 @req OTA-2 @req PWR-5 @req OTA-20 @req OTA-21 @req OTA-23 */
#include "ota_probation.h"

#include <stdio.h>
#include <string.h>

#include "crash_report.h"

ota_probation_t ota_probation_verdict(uint32_t loop_ms, bool has_credentials, bool origin_answered, bool broker_seen, bool screen_shown)
{
    if (loop_ms < OTA_PROBATION_MINIMUM_MS) return OTA_PROBATION_WAIT;
    if (!screen_shown) return OTA_PROBATION_ROLL_BACK;
    if (!has_credentials || origin_answered || broker_seen) return OTA_PROBATION_CONFIRM;
    return loop_ms >= OTA_PROBATION_DEADLINE_MS ? OTA_PROBATION_ROLL_BACK : OTA_PROBATION_WAIT;
}

bool ota_wake_decides(bool sleeps, bool screen_shown)
{
    return sleeps && screen_shown;
}

bool ota_handover_keeps(bool handover, bool sleeps, bool screen_shown)
{
    return handover && !ota_wake_decides(sleeps, screen_shown);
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

#define RECEIVE_MAGIC 0x5243565au   /* "RCVZ": change it with ota_receive_t's layout */

bool ota_receive_boot(ota_receive_t *kept)
{
    if (kept->magic != RECEIVE_MAGIC) *kept = (ota_receive_t) {.magic = RECEIVE_MAGIC};   /* a power-on */
    bool only = kept->receive_next;
    kept->receive_next = 0;
    return only;
}

bool ota_receive_restart(ota_receive_t *kept, const char *version)
{
    if (strncmp(kept->version, version, sizeof kept->version - 1)) {
        snprintf(kept->version, sizeof kept->version, "%s", version);
        kept->restarts = 0;
    }
    if (kept->restarts >= OTA_RECEIVE_RESTARTS || kept->all >= OTA_RECEIVE_RESTARTS_ALL) return false;
    kept->restarts++;
    kept->all++;
    kept->receive_next = 1;
    return true;
}
