/* @req DEV-27 @req SEC-22 @req PLG-101 */
#include "pass_gauge.h"

#define WINDOW_MS 60000u

void pass_gauge_note(pass_gauge_t *gauge, uint32_t now_ms)
{
    if (!gauge->seen) {
        gauge->seen = 1;
        gauge->window_start_ms = now_ms;
    } else {
        uint32_t gap = now_ms - gauge->last_ms;
        gauge->boot_max_ms = gap > gauge->boot_max_ms ? gap : gauge->boot_max_ms;
        gauge->window_max_ms = gap > gauge->window_max_ms ? gap : gauge->window_max_ms;
    }
    gauge->last_ms = now_ms;
    uint32_t elapsed = now_ms - gauge->window_start_ms;
    if (elapsed >= WINDOW_MS) {
        gauge->previous_max_ms = elapsed >= 2 * WINDOW_MS ? 0 : gauge->window_max_ms;
        gauge->window_max_ms = 0;
        gauge->window_start_ms = now_ms;
    }
}

uint32_t pass_gauge_recent_ms(const pass_gauge_t *gauge)
{
    return gauge->window_max_ms > gauge->previous_max_ms ? gauge->window_max_ms : gauge->previous_max_ms;
}

enum { HOLD_NOTHING, HOLD_UP, HOLD_RUNS };

void pass_hold_start(pass_hold_t *hold)
{
    hold->state = HOLD_UP;
}

bool pass_hold_over(pass_hold_t *hold, uint32_t now_ms, uint32_t hold_ms)
{
    if (hold->state == HOLD_UP) {
        hold->since_ms = now_ms;
        hold->state = HOLD_RUNS;
    } else if (hold->state == HOLD_RUNS && now_ms - hold->since_ms >= hold_ms) {
        hold->state = HOLD_NOTHING;
        return true;
    }
    return false;
}
