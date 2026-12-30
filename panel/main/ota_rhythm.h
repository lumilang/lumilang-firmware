/* @req OTA-3
 *
 * When the unattended manifest check runs next, and what a conditional reply
 * means. No ESP-IDF here: panel/test/test_ota_rhythm.c drives it with a fake
 * clock and a fake page.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define OTA_RHYTHM_BOOT_SECONDS   60u            /* the first check after the network comes up */
#define OTA_RHYTHM_HOUR_SECONDS   3600u
#define OTA_RHYTHM_RETRY_SECONDS  120u           /* after the first failure in a row; doubles per failure */
#define OTA_RHYTHM_RETRY_CEILING  (8u * 3600u)
#define OTA_RHYTHM_DEFER_MAX      5u             /* minutes a due check waits for Settings to close, at most */
#define OTA_RHYTHM_ETAG_MAX       48             /* GitHub Pages sends 15 bytes, quotes included */

typedef enum {
    OTA_CHECK_SKIPPED,      /* no network, or the update partition was busy: nothing was asked */
    OTA_CHECK_FAILED,       /* asked, and the page did not answer with a manifest or a 304 */
    OTA_CHECK_REACHED,
} ota_check_t;

typedef enum {
    OTA_REPLY_FAILED,
    OTA_REPLY_UNCHANGED,    /* 304 to the ETag this check sent */
    OTA_REPLY_READ,         /* 200: a manifest to judge */
} ota_reply_t;

typedef struct {
    uint32_t phase_seconds;         /* the wait after the first reached check, drawn per boot */
    uint32_t failures;              /* checks in a row that did not reach the page */
    bool phase_spent;
    uint32_t deferred;              /* waits of the check now due */
    char etag[OTA_RHYTHM_ETAG_MAX]; /* the manifest last found to hold nothing to install; "" sends none */
} ota_rhythm_t;

/* `draw` is a random number taken at each boot, so two panels powered on together check at different points of the hour. */
void ota_rhythm_begin(ota_rhythm_t *rhythm, uint32_t draw);

/* The ETag to send as If-None-Match, or NULL for an unconditional fetch. */
const char *ota_rhythm_condition(const ota_rhythm_t *rhythm);

ota_reply_t ota_rhythm_reply(int status, bool sent_condition);

/* Keeps `etag` for the next check; NULL, empty, too long or carrying a control byte keeps none. */
void ota_rhythm_remember(ota_rhythm_t *rhythm, const char *etag);

/* May an unattended pass ask the page? Only while updates come from the firmware site, or are off with a person's own
 * install to finish (`off_unfinished`: its image is unconfirmed, OTA-4, or this boot only receives it, OTA-23), and no
 * server manages the panel (OTA-24) and no hold asked for quiet: else it is OTA_CHECK_SKIPPED and sends nothing. @req OTA-3 */
static inline bool ota_rhythm_may_ask(bool from_site, bool off_unfinished, bool managed, bool hold)
{
    return (from_site || off_unfinished) && !managed && !hold;
}

/* May a due unattended check wait OTA_RHYTHM_BOOT_SECONDS more because Settings is up (`busy`), whose redraws need the heap
 * a TLS session takes? Never before the first check reached the page, never on probation, at most OTA_RHYTHM_DEFER_MAX
 * times for one check; never for low memory, so no panel is kept from its updates. @req OTA-3 */
bool ota_rhythm_defer(ota_rhythm_t *rhythm, bool busy, bool probation);

/* Seconds until the next unattended check, after one that ended as `outcome`; `probation` (an unconfirmed image)
 * retries a failure every minute, since the image is kept only if the origin answers within OTA-4's deadline. */
uint32_t ota_rhythm_next(ota_rhythm_t *rhythm, ota_check_t outcome, bool probation);
