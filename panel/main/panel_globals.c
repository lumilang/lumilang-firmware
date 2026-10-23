/* The firmware side of global state: g.time.* fed from the panel's own clock (globals.json "time"), g.batt.* from the
 * cell power_sleep reads ("battery"). @req UI-89 @req HA-40 @req UI-125 */
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "lumilang.h"
#include "panel.h"
#include "panel_globals.h"
#include "panel_time.h"

enum { K_YEAR, K_MONTH, K_DAY, K_WEEKDAY, K_HOUR, K_MINUTE, K_SECOND, K_VALID, K_N };
enum { B_PRESENT, B_LEVEL, B_STATE, B_ALERT, B_EST, B_N };

#define LCD_LEVEL_MS 60000   /* an LCD's level moves at most once a minute */

/* lumilang-tools globals.json, key for key; panel/test/test_panel_globals.py holds the two equal. */
static const char *const KEY[K_N] = {
    [K_YEAR] = "g.time.year",       [K_MONTH] = "g.time.month",   [K_DAY] = "g.time.day",
    [K_WEEKDAY] = "g.time.weekday", [K_HOUR] = "g.time.hour",     [K_MINUTE] = "g.time.minute",
    [K_SECOND] = "g.time.second",   [K_VALID] = "g.time.valid",
};
static const char *const BATTERY_KEY[B_N] = {
    [B_PRESENT] = "g.batt.present", [B_LEVEL] = "g.batt.level", [B_STATE] = "g.batt.state",
    [B_ALERT] = "g.batt.alert",     [B_EST] = "g.batt.est",
};

static panel_globals_clock_t s_clock;
static uint32_t s_period;
static int64_t s_due;   /* 0: nothing declared, nothing to feed */
static panel_battery_t s_battery = { .shown = PANEL_BATTERY_NONE };   /* survives init: power_boot reads the cell first */
static uint8_t s_level = PANEL_BATTERY_NONE;   /* the level settled on for the glass */
static int64_t s_level_ms;
static bool s_settled;   /* s_level is this reading's: settled once a reading, so the record and the document agree */

static unsigned wanted_of(const char *const *keys, int count)
{
    unsigned m = 0;
    for (int at = 0; at < count; at++)
        if (lumilang_value_wanted(keys[at])) m |= 1u << at;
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
        if (valid || k == K_VALID) lumilang_value_set_number(KEY[k], v[k]);
        else lumilang_value_clear(KEY[k]);
    }
}

uint8_t panel_battery_level(uint8_t shown, uint8_t percent, uint8_t estimate, bool paper)
{
    unsigned step = paper ? 10 : estimate ? 5 : 1, margin = paper ? 3 : 2, at = percent > 100 ? 100 : percent;
    unsigned nearest = (at + step / 2) / step * step;
    if (shown == PANEL_BATTERY_NONE || shown % step) return (uint8_t) (nearest > 100 ? 100 : nearest);   /* a new grid starts afresh */
    bool past = 2 * at >= 2u * shown + step + 2 * margin || 2 * at + step + 2 * margin <= 2u * shown;   /* the boundary is half a step out */
    return past ? (uint8_t) (nearest > 100 ? 100 : nearest) : shown;
}

/* The level the glass shows for the reading now; an LCD's holds a minute after it moved, unless the clock stepped back. */
static void settle(void)
{
    int64_t ms = 0;
    if (s_settled) return;
    s_settled = true;
    if (s_clock) s_clock(&ms);
    if (!s_battery.present) {
        s_level = PANEL_BATTERY_NONE;
        return;
    }
    bool paper = panel_display_is_epd();
    uint8_t level = panel_battery_level(s_level != PANEL_BATTERY_NONE ? s_level : s_battery.shown, s_battery.percent, s_battery.estimate, paper);
    if (level == s_level || (!paper && s_level != PANEL_BATTERY_NONE && ms >= s_level_ms && ms - s_level_ms < LCD_LEVEL_MS)) return;
    s_level = level;
    s_level_ms = ms;
}

/* The wanted battery keys; a board that measures no cell feeds present 0 and clears the rest to their defaults. */
static void feed_battery(unsigned want)
{
    if (!want) return;
    settle();
    const int values[B_N] = { s_battery.present, s_level, s_battery.state, s_battery.alert, s_battery.estimate };
    for (int at = 0; at < B_N; at++) {
        if (!(want & (1u << at))) continue;
        if (s_battery.present || at == B_PRESENT) lumilang_value_set_number(BATTERY_KEY[at], values[at]);
        else lumilang_value_clear(BATTERY_KEY[at]);
    }
}

/* Feed now and say when next: every second while g.time.second is declared, else just past the minute. */
static void feed_and_plan(void)
{
    int64_t ms;
    bool valid = s_clock(&ms);
    unsigned want = wanted_of(KEY, K_N);
    feed(want, valid, ms);
    feed_battery(wanted_of(BATTERY_KEY, B_N));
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
    lumilang_values_apply();
    return true;
}

void panel_globals_battery(const panel_battery_t *battery)
{
    s_battery = *battery;
    s_settled = false;
    unsigned want = s_clock ? wanted_of(BATTERY_KEY, B_N) : 0;   /* before init: the first build's want callback feeds it */
    if (!want) return;
    feed_battery(want);
    lumilang_values_apply();
}

bool panel_globals_battery_read(void)
{
    return s_clock && wanted_of(BATTERY_KEY, B_N);
}

uint16_t panel_globals_battery_glass(void)
{
    settle();
    if (!s_battery.present) return PANEL_BATTERY_NONE;
    unsigned facts = (s_battery.state & 7u) | (s_battery.alert & 3u) << 3 | (s_battery.estimate & 3u) << 5;
    return (uint16_t) (facts << 8 | s_level);
}

panel_battery_t panel_globals_battery_of_glass(uint16_t glass)
{
    unsigned facts = glass >> 8, level = glass & 0xFF;
    if (level > 100) return (panel_battery_t) { .shown = PANEL_BATTERY_NONE };
    return (panel_battery_t) { .present = true, .percent = (uint8_t) level, .state = facts & 7u, .alert = (facts >> 3) & 3u,
                               .estimate = (facts >> 5) & 3u, .shown = (uint8_t) level };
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
    s_level = PANEL_BATTERY_NONE;
    s_settled = false;
    for (int k = 0; k < K_N; k++) lumilang_value_clear(KEY[k]);
    for (int at = 0; at < B_N; at++) lumilang_value_clear(BATTERY_KEY[at]);
    lumilang_values_on_want(feed_and_plan);   /* before the build that changed the wanted set: it reads these */
}
