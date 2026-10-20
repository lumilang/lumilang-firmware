#pragma once
/* @req DEV-27 - the longest gap between two passes of the display loop: since boot, and over the last full minute and this one. */
#include <stdint.h>

typedef struct {
    uint32_t last_ms, boot_max_ms, window_start_ms, window_max_ms, previous_max_ms;
    int seen;
} pass_gauge_t;

/* One call per pass of the loop, at `now_ms`. */
void pass_gauge_note(pass_gauge_t *gauge, uint32_t now_ms);

/* The longest gap since the previous full minute began. */
uint32_t pass_gauge_recent_ms(const pass_gauge_t *gauge);
