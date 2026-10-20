#pragma once
/* Test-only wake hardware: records every arm and disarm in order, owns causes by the bits wake_source.h names.
 * Never linked into an image (PWR-9: no fake source in a published image). @req PWR-9 */
#include <stddef.h>

#include "wake_source.h"

typedef struct {
    bool armed;                 /* true: arm, false: disarm */
    wake_class_t wake_class;
    int16_t pin;
    sleep_mode_t mode;
    uint32_t seconds;
} fake_wake_call_t;

extern const wake_class_operations_t fake_wake_operations[WAKE_CLASS_COUNT];

void fake_wake_reset(void);
size_t fake_wake_commit_count(void);
size_t fake_wake_call_count(void);
const fake_wake_call_t *fake_wake_call(size_t index);
/* The next arms of this class fail, as a pad the hardware refuses would. */
void fake_wake_fail_arm(wake_class_t wake_class, bool fail);
