#pragma once
/* @req PLG-30 - the two calls panel_time_ask_again() makes of lwIP's SNTP client: the host has no second request to make. */
#include <stdbool.h>

static inline bool esp_sntp_enabled(void) { return true; }
static inline bool esp_sntp_restart(void) { return true; }
