/* @req AUD-1. Shared by the audio layer's host test files. */
#pragma once

#include <stdio.h>

#include "board_audio.h"
#include "esp_log.h"

extern int failures;
#define CHECK(condition, what) do { if (!(condition)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); failures++; } } while (0)

void core_cases(void);
/* The scenario of golden/NAME.trace on stdout; false for a name with no scenario. */
bool core_trace(const char *name);
