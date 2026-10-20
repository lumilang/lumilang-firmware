/* @req HW-97 @req DEV-27. The fake task watchdog: epd_stub.c counts how long the calling task goes without a feed. */
#pragma once
#include "esp_err.h"

esp_err_t esp_task_wdt_reset(void);
