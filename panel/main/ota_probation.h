#pragma once
/*
 * Whether a new image is kept, rolled back or still on probation, and when a version has had its tries.
 * Pure logic, no IDF: panel/test/test_ota_probation.c asks it with cc. @req OTA-4 @req OTA-2 @req PWR-5
 */
#include <stdbool.h>
#include <stdint.h>

#define OTA_PROBATION_MINIMUM_MS (60u * 1000u)
#if PANEL_SIM
#define OTA_PROBATION_DEADLINE_MS (150u * 1000u)   /* the bench's: a QEMU run sees a rollback without ten minutes */
#else
#define OTA_PROBATION_DEADLINE_MS (10u * 60u * 1000u)
#endif
#define OTA_TRIES_MAX 3

typedef enum { OTA_PROBATION_WAIT, OTA_PROBATION_CONFIRM, OTA_PROBATION_ROLL_BACK } ota_probation_t;

/* After loop_ms of the UI loop: confirm once the followed origin answered (or there is nothing to reach it with),
 * roll back at the deadline, else wait. */
ota_probation_t ota_probation_verdict(uint32_t loop_ms, bool has_credentials, bool origin_answered);

/* The try count once `version` starts another install, from what NVS held (`tried`, `count`). */
uint8_t ota_tries_after(const char *tried, uint8_t count, const char *version);

/* True when a version at this count has failed OTA_TRIES_MAX tries and is not fetched again. */
bool ota_tries_spent(uint8_t count);
