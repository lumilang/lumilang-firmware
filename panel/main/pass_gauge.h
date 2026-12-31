#pragma once
/* @req DEV-27 @req SEC-22 @req PLG-101 - the longest gap between two passes of the display loop: since boot, and over the last full minute and this one; and
 * whether the loop kept passing for a while after something went up. */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t last_ms, boot_max_ms, window_start_ms, window_max_ms, previous_max_ms;
    int seen;
} pass_gauge_t;

/* One call per pass of the loop, at `now_ms`. */
void pass_gauge_note(pass_gauge_t *gauge, uint32_t now_ms);

/* The longest gap since the previous full minute began. */
uint32_t pass_gauge_recent_ms(const pass_gauge_t *gauge);

/* Something that went up, held until it has proved itself: a zeroed one waits for nothing. */
typedef struct {
    uint32_t since_ms;
    volatile uint8_t state;   /* nothing waits; went up; its clock runs */
} pass_hold_t;

/* It went up: its clock starts at the end of the next pass, so the pass that draws it counts. */
void pass_hold_start(pass_hold_t *hold);

/* One call at the end of every pass: true once, when a pass ends `hold_ms` or more after that. */
bool pass_hold_over(pass_hold_t *hold, uint32_t now_ms, uint32_t hold_ms);
