/* @req SEC-43 @req SEC-71 */
#include "grant.h"

#include <stdio.h>

enum { HOUR = 3600, TOLERANCE = 30 };   /* values.json: clock_tolerance_s */

bool grant_give(grant_t *grant, grant_clock_t clock, uint32_t seconds, uint32_t not_after, grant_store_t store, void *context)
{
    if (not_after && not_after < clock.now + seconds) seconds = not_after > clock.now ? not_after - clock.now : 0;
    if (!clock.now || !seconds) return false;
    /* The hour that begins now is taken off here already. */
    grant_t given = {.until = clock.now + seconds, .latest = clock.now, .hours = (uint16_t) ((seconds - 1) / HOUR), .begun = true, .hour_s = clock.running_s};
    if (!store(context, &given)) return false;
    *grant = given;
    return true;
}

void grant_end(grant_t *grant, grant_store_t store, void *context)
{
    *grant = (grant_t) {0};
    grant->unsaved = !store(context, grant);
}

grant_state_t grant_step(grant_t *grant, grant_clock_t clock, grant_store_t store, void *context)
{
    if (!grant->until) {
        if (grant->unsaved) grant_end(grant, store, context);
        return GRANT_ENDED;
    }
    uint32_t hours = grant->begun ? (clock.running_s - grant->hour_s) / HOUR : 1;
    if (clock.now >= grant->until || hours > grant->hours) {
        grant_end(grant, store, context);
        return GRANT_ENDED;
    }
    if (hours) {
        grant_t next = *grant;
        next.hours -= (uint16_t) hours;
        next.hour_s = grant->begun ? grant->hour_s + hours * HOUR : clock.running_s;
        next.begun = true;
        if (!store(context, &next)) return GRANT_WAITS;
        *grant = next;
    }
    return clock.now && clock.now + TOLERANCE >= grant->latest ? GRANT_LIVE : GRANT_WAITS;
}

void grant_seen(grant_t *grant, uint32_t now)
{
    if (grant->until && now > grant->latest) grant->latest = now;
}

void grant_write(const grant_t *grant, char text[GRANT_TEXT])
{
    snprintf(text, GRANT_TEXT, "%lu.%lu.%u", (unsigned long) grant->until, (unsigned long) grant->latest, grant->hours);
}

void grant_read(grant_t *grant, const char *text)
{
    unsigned long until, latest;
    unsigned hours;
    char more;
    *grant = (grant_t) {0};
    if (sscanf(text, "%10lu.%10lu.%5u%c", &until, &latest, &hours, &more) != 3 || until > UINT32_MAX || latest > UINT32_MAX || hours > UINT16_MAX) return;
    *grant = (grant_t) {.until = (uint32_t) until, .latest = (uint32_t) latest, .hours = (uint16_t) hours};
}
