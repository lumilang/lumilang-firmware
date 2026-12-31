#pragma once
/*
 * Whether a new image is kept, rolled back or still on probation, and when a version has had its tries.
 * Pure logic, IDF's reset reasons its one type: panel/test/test_ota_probation.c asks it with cc and the host shim.
 * @req OTA-4 @req OTA-2 @req PWR-5 @req OTA-20 @req OTA-21 @req OTA-23
 */
#include <stdbool.h>
#include <stdint.h>

#include "esp_system.h"

#define OTA_PROBATION_MINIMUM_MS (60u * 1000u)
#if PANEL_SIM
#define OTA_PROBATION_DEADLINE_MS (150u * 1000u)   /* the bench's: a QEMU run sees a rollback without ten minutes */
#else
#define OTA_PROBATION_DEADLINE_MS (10u * 60u * 1000u)
#endif
#define OTA_TRIES_MAX 3
#define OTA_RECEIVE_RESTARTS 2   /* restarts into a boot that only receives, per version and power-on (OTA-23) */
#define OTA_RECEIVE_RESTARTS_ALL 4   /* and for all versions: two sources taking turns cannot restart it for ever */
#define OTA_CRASHES_MAX 3   /* fault resets (reset_was_fault), with no stable run between, that end an over-the-air image */
#if PANEL_SIM
#define OTA_STABLE_MS (300u * 1000u)
#else
#define OTA_STABLE_MS (10u * 60u * 1000u)   /* an image that ran this long without a reset has earned its crashes back */
#endif

typedef enum { OTA_PROBATION_WAIT, OTA_PROBATION_CONFIRM, OTA_PROBATION_ROLL_BACK } ota_probation_t;

/* After loop_ms of the UI loop: confirm once the followed origin answered, a broker session was accepted this boot
 * (whatever the store says, OTA-20) or there is nothing to reach either with; roll back at the deadline, or after the minimum
 * when the display did not start; else wait. */
ota_probation_t ota_probation_verdict(uint32_t loop_ms, bool has_credentials, bool origin_answered, bool broker_seen, bool screen_shown);

/* True when a deep sleeper decides on its image itself, at the end of a wake; without its display it decides as any other panel does. */
bool ota_wake_decides(bool sleeps, bool screen_shown);

/* True when an image installed at a cable is kept now, at a finished pass, its display started or not. @req OTA-20 */
bool ota_handover_keeps(bool handover, bool sleeps, bool screen_shown);

/* The try count once `version` starts another install, from what NVS held (`tried`, `count`). A try is counted once its
 * image is whole and about to boot: a download that never finished changed nothing and costs none (OTA-23). */
uint8_t ota_tries_after(const char *tried, uint8_t count, const char *version);

/* The crash count after a boot that `why` started: one more after a panic or a watchdog, else as it was, a brownout
 * included, which a weak supply repeats on any image (a stable run clears it). @req OTA-21 */
uint8_t ota_crashes_after(uint8_t count, esp_reset_reason_t why);

/* True when that many crashes in a row end an image that was installed over the air. */
bool ota_crash_loop(uint8_t count);

/* True when a version at this count has failed OTA_TRIES_MAX tries and is not fetched again. */
bool ota_tries_spent(uint8_t count);

#define OTA_OFFER_URL_SIZE 240   /* a server's offer url and its NUL */

/* OTA-23's record, kept over a software restart in RTC memory (random at power-on); `offer` is "" for none. */
typedef struct {
    uint32_t magic;
    uint8_t receive_next, restarts, all;
    char version[32];
    bool managed;
    char offer[OTA_OFFER_URL_SIZE];
} ota_receive_t;

/* Once at boot: true when this boot only receives. The mark goes as it is read, so any later reset starts every app. */
bool ota_receive_boot(ota_receive_t *kept);

/* True when a failed transfer of `version` may restart the panel into such a boot; then it is counted and marked. */
bool ota_receive_restart(ota_receive_t *kept, const char *version);
