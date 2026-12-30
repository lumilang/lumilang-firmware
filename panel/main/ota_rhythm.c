/* @req OTA-3 */
#include "ota_rhythm.h"

#include <string.h>

void ota_rhythm_begin(ota_rhythm_t *rhythm, uint32_t draw)
{
    memset(rhythm, 0, sizeof *rhythm);
    rhythm->phase_seconds = 1 + draw % OTA_RHYTHM_HOUR_SECONDS;
}

const char *ota_rhythm_condition(const ota_rhythm_t *rhythm)
{
    return rhythm->etag[0] ? rhythm->etag : NULL;
}

ota_reply_t ota_rhythm_reply(int status, bool sent_condition)
{
    if (status == 200) return OTA_REPLY_READ;
    if (status == 304 && sent_condition) return OTA_REPLY_UNCHANGED;
    return OTA_REPLY_FAILED;
}

void ota_rhythm_remember(ota_rhythm_t *rhythm, const char *etag)
{
    rhythm->etag[0] = 0;
    size_t length = etag ? strnlen(etag, OTA_RHYTHM_ETAG_MAX) : 0;
    if (length == 0 || length == OTA_RHYTHM_ETAG_MAX) return;
    for (size_t index = 0; index < length; index++) {
        if ((unsigned char) etag[index] < 0x20 || etag[index] == 0x7f) return;   /* it goes back out as a header */
    }
    memcpy(rhythm->etag, etag, length + 1);
}

bool ota_rhythm_defer(ota_rhythm_t *rhythm, bool busy, bool probation)
{
    if (busy && !probation && rhythm->phase_spent && rhythm->deferred < OTA_RHYTHM_DEFER_MAX) {
        rhythm->deferred++;
        return true;
    }
    rhythm->deferred = 0;
    return false;
}

uint32_t ota_rhythm_next(ota_rhythm_t *rhythm, ota_check_t outcome, bool probation)
{
    if (outcome == OTA_CHECK_SKIPPED) return OTA_RHYTHM_BOOT_SECONDS;
    if (outcome == OTA_CHECK_FAILED) {
        uint32_t doublings = rhythm->failures < 16 ? rhythm->failures : 16;
        rhythm->failures++;
        if (probation) return OTA_RHYTHM_BOOT_SECONDS;
        uint32_t wait = OTA_RHYTHM_RETRY_SECONDS << doublings;
        return wait < OTA_RHYTHM_RETRY_CEILING ? wait : OTA_RHYTHM_RETRY_CEILING;
    }
    rhythm->failures = 0;
    if (!rhythm->phase_spent) {
        rhythm->phase_spent = true;
        return rhythm->phase_seconds;
    }
    return OTA_RHYTHM_HOUR_SECONDS;
}
