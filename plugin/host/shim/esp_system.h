#pragma once
/* @req PLG-21
 * @req PLG-30 */
#include "esp_err.h"

/* A device restart. Several paths in panel/main end in one, and every caller
 * was written against the property that the code after it does not run - so
 * the double records the fact and ends the calling task rather than
 * returning. plugin/host/platform/fake_platform_reset.c is where and why. */
void esp_restart(void);
