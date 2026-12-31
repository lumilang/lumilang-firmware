/* @req SEC-43 @req SEC-71 */
#include "grant.h"

#include <stdio.h>

enum { HOUR = 3600, TOLERANCE = 30 };   /* values.json: clock_tolerance_s */

bool grant_give(grant_t *grant, grant_clock_t clock, uint32_t seconds, const grant_t *within, grant_store_t store, void *context)
{
    if (within && (!within->until || within->until <= clock.now)) return false;
    if (within && within->until - clock.now < seconds) seconds = within->until - clock.now;
    if (!clock.now || !seconds) return false;
    /* The hour that begins now is taken off here already. */
    grant_t given = {.until = clock.now + seconds, .latest = clock.now, .hours = (uint16_t) ((seconds - 1) / HOUR), .begun = true, .hour_s = clock.running_s};
    if (!store(context, &given)) return false;
    *grant = given;
    return true;
}

bool grant_end(grant_t *grant, grant_store_t store, void *context)
{
    *grant = (grant_t) {0};
    grant->unsaved = !store(context, grant);
    return !grant->unsaved;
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

/* A number of digits alone, up to `most`, with `end` behind it; `text` goes past both. */
static bool number_read(const char **text, uint32_t most, char end, uint32_t *number)
{
    uint64_t value = 0;
    const char *at = *text;
    for (; *at >= '0' && *at <= '9' && value <= most; at++) value = value * 10 + (uint64_t) (*at - '0');
    bool good = at != *text && value <= most && *at == end;
    *number = (uint32_t) value;
    *text = at + 1;
    return good;
}

void grant_read(grant_t *grant, const char *text)
{
    uint32_t until, latest, hours;
    *grant = (grant_t) {0};
    if (number_read(&text, UINT32_MAX, '.', &until) && number_read(&text, UINT32_MAX, '.', &latest) && number_read(&text, UINT16_MAX, '\0', &hours)) {
        *grant = (grant_t) {.until = until, .latest = latest, .hours = (uint16_t) hours};
    }
}
