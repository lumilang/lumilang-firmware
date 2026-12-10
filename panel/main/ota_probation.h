#pragma once
/*
 * Whether a new image is kept, rolled back or still on probation, and when a version has had its tries.
 * Pure logic, IDF's reset reasons its one type: panel/test/test_ota_probation.c asks it with cc and the host shim.
 * @req OTA-4 @req OTA-2 @req PWR-5 @req OTA-20 @req OTA-21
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
#define OTA_CRASHES_MAX 3   /* fault resets (reset_was_fault), with no stable run between, that end an over-the-air image */
#if PANEL_SIM
#define OTA_STABLE_MS (300u * 1000u)
#else
#define OTA_STABLE_MS (10u * 60u * 1000u)   /* an image that ran this long without a reset has earned its crashes back */
#endif

typedef enum { OTA_PROBATION_WAIT, OTA_PROBATION_CONFIRM, OTA_PROBATION_ROLL_BACK } ota_probation_t;

/* After loop_ms of the UI loop: confirm once the followed origin answered, a broker session was accepted this boot
 * (whatever the store says, OTA-20) or there is nothing to reach either with; roll back at the deadline, else wait. */
ota_probation_t ota_probation_verdict(uint32_t loop_ms, bool has_credentials, bool origin_answered, bool broker_seen);

/* The try count once `version` starts another install, from what NVS held (`tried`, `count`). */
uint8_t ota_tries_after(const char *tried, uint8_t count, const char *version);

/* The crash count after a boot that `why` started: one more after a panic or a watchdog, else as it was, a brownout
 * included, which a weak supply repeats on any image (a stable run clears it). @req OTA-21 */
uint8_t ota_crashes_after(uint8_t count, esp_reset_reason_t why);

/* True when that many crashes in a row end an image that was installed over the air. */
bool ota_crash_loop(uint8_t count);

/* True when a version at this count has failed OTA_TRIES_MAX tries and is not fetched again. */
bool ota_tries_spent(uint8_t count);
