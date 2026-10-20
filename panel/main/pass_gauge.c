/* @req DEV-27 */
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
