/* The firmware side of global state: g.time.* fed from the panel's own clock (globals.json "time"). @req UI-89 @req HA-40 */
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "lumilang.h"
#include "panel_globals.h"
#include "panel_time.h"

enum { K_YEAR, K_MONTH, K_DAY, K_WEEKDAY, K_HOUR, K_MINUTE, K_SECOND, K_VALID, K_N };

/* lumilang-tools globals.json, key for key; panel/test/test_panel_globals.py holds the two equal. */
static const char *const KEY[K_N] = {
    [K_YEAR] = "g.time.year",       [K_MONTH] = "g.time.month",   [K_DAY] = "g.time.day",
    [K_WEEKDAY] = "g.time.weekday", [K_HOUR] = "g.time.hour",     [K_MINUTE] = "g.time.minute",
    [K_SECOND] = "g.time.second",   [K_VALID] = "g.time.valid",
};

static panel_globals_clock_t s_clock;
static uint32_t s_period;
static int64_t s_due;   /* 0: nothing declared, nothing to feed */

static unsigned wanted(void)
{
    unsigned m = 0;
    for (int k = 0; k < K_N; k++)
        if (lumilang_global_wanted(KEY[k])) m |= 1u << k;
    return m;
}

/* The wanted keys set from the clock; before a sync only valid = 0, the rest cleared to their defaults. */
static void feed(unsigned want, bool valid, int64_t ms)
{
    time_t t = (time_t) (ms / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    const int v[K_N] = { tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_wday, tm.tm_hour, tm.tm_min,
                         tm.tm_sec, valid };
    for (int k = 0; k < K_N; k++) {
        if (!(want & (1u << k))) continue;
        if (valid || k == K_VALID) lumilang_global_set_num(KEY[k], v[k]);
        else lumilang_global_clear(KEY[k]);
    }
}

/* Feed now and say when next: every second while g.time.second is declared, else just past the minute. */
static void feed_and_plan(void)
{
    int64_t ms;
    bool valid = s_clock(&ms);
    unsigned want = wanted();
    feed(want, valid, ms);
    s_period = !want ? 0 : (want & (1u << K_SECOND)) ? 1000 : (uint32_t) (60000 - ms % 60000) + 20;
    s_due = s_period ? ms + s_period : 0;
}

uint32_t panel_globals_period(void) { return s_period; }

bool panel_globals_service(void)
{
    int64_t ms;
    if (!s_due) return false;
    s_clock(&ms);
    if (ms < s_due && s_due - ms <= s_period) return false;   /* a clock stepped back re-plans, never stalls */
    feed_and_plan();
    lumilang_global_apply();
    return true;
}

static bool panel_clock(int64_t *ms)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    *ms = (int64_t) tv.tv_sec * 1000 + tv.tv_usec / 1000;
    return panel_time_now(NULL);
}

void panel_globals_init(panel_globals_clock_t clock)
{
    s_clock = clock ? clock : panel_clock;
    s_period = 0;
    s_due = 0;
    for (int k = 0; k < K_N; k++) lumilang_global_clear(KEY[k]);
    lumilang_global_on_want(feed_and_plan);   /* before the build that changed the wanted set: it reads these */
}
