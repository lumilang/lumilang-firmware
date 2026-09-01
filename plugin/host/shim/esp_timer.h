#pragma once
/* @req PLG-21
 *
 * A clock the test owns.
 *
 * Not the host's wall clock. A plugin that stamps an audit record with
 * esp_timer_get_time() produces output a test wants to assert on byte for
 * byte, and a real clock makes that output different on every run - which
 * ends with the assertion being weakened to "contains a number" and the
 * timestamp never being checked again.
 *
 * So it starts at zero and does not move unless something moves it:
 * host_clock_advance_us() from a test, or the render loop's tick.
 */
#include <stdint.h>

int64_t esp_timer_get_time(void);

void host_clock_set_us(int64_t us);
void host_clock_advance_us(int64_t us);
