/* The firmware side of global state: g.time.* fed from the panel's own clock (globals.json "time"), g.batt.* from the
 * cell power_sleep reads ("battery"), g.sys.* from the panel's own heap, chip sensor and idle time ("system").
 * up/health reads the load, PSRAM and temperature through its own sampler (DEV-56).
 * @req UI-89 @req HA-40 @req UI-125 @req UI-164 @req DEV-56 */
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "lumilang.h"
#include "panel.h"
#include "panel_globals.h"
#include "panel_time.h"
#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc_caps.h"
#if SOC_TEMP_SENSOR_SUPPORTED && defined(PANEL_SYS_TEMP)   /* the sensor's driver costs flash: linked only where the build asks */
#define SYSTEM_TEMPERATURE 1
#include "driver/temperature_sensor.h"
#include "esp_timer.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "soc/sens_struct.h"
#endif
#endif
#endif

enum { K_YEAR, K_MONTH, K_DAY, K_WEEKDAY, K_HOUR, K_MINUTE, K_SECOND, K_VALID, K_N };
enum { B_PRESENT, B_LEVEL, B_STATE, B_ALERT, B_EST, B_N };
enum { S_HEAP, S_HEAP_MIN, S_PSRAM, S_BLOCK, S_TEMP, S_CPU, S_N, S_PSRAM_MIN = S_N, S_FIGURES };   /* S_PSRAM_MIN: health's, no key */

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
static const char *const SYSTEM_KEY[S_N] = {
    [S_HEAP] = "g.sys.heap",   [S_HEAP_MIN] = "g.sys.heap_min", [S_PSRAM] = "g.sys.psram",
    [S_BLOCK] = "g.sys.block", [S_TEMP] = "g.sys.temp",         [S_CPU] = "g.sys.cpu",
};

static panel_globals_clock_t s_clock;
static uint32_t s_period;
static int64_t s_due;   /* 0: nothing declared, nothing to feed */
static panel_battery_t s_battery = { .shown = PANEL_BATTERY_NONE };   /* survives init: power_boot reads the cell first */
static uint8_t s_level = PANEL_BATTERY_NONE;   /* the level settled on for the glass */
static int64_t s_level_ms;
static bool s_settled;   /* s_level is this reading's: settled once a reading, so the record and the document agree */
static unsigned s_system_readable, s_system_want;   /* the g.sys keys this board reads; those of them the glass declares */

#if defined(ESP_PLATFORM)
#ifdef SYSTEM_TEMPERATURE
static temperature_sensor_handle_t s_chip_sensor;   /* installed only while g.sys.temp is declared or health reads it */
#endif

/* PSRAM only where it booted, the chip's temperature where it has a sensor, the load only where run time is counted. */
static unsigned system_readable(void)
{
    unsigned readable = 1u << S_HEAP | 1u << S_HEAP_MIN | 1u << S_BLOCK;
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) readable |= 1u << S_PSRAM;
#ifdef SYSTEM_TEMPERATURE
    readable |= 1u << S_TEMP;
#endif
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    readable |= 1u << S_CPU;
#endif
    return readable;
}

#ifdef SYSTEM_TEMPERATURE
/* Whether the sensor's conversion finishes within 1 ms. IDF's esp32s3 read spins on tsens_ready with interrupts masked and
 * no bound, and QEMU never sets it: polled here once, bounded, before that read is ever made. */
static bool sensor_answers(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    SENS.sar_tctrl.tsens_dump_out = 1;   /* outside IDF's rtc_spinlock: one bounded poll at start, never beside a read */
    int64_t until = esp_timer_get_time() + 1000;
    bool ready = false;
    while (!(ready = SENS.sar_tctrl.tsens_ready) && esp_timer_get_time() < until) {
    }
    SENS.sar_tctrl.tsens_dump_out = 0;
    return ready;
#else
    return true;   /* the esp32c3's and esp32p4's reads wait on nothing */
#endif
}

static void sensor_stop(void)
{
    temperature_sensor_disable(s_chip_sensor);
    temperature_sensor_uninstall(s_chip_sensor);
    s_chip_sensor = NULL;
}
#endif

/* The chip's sensor runs while `want` holds S_TEMP (enabling it busy-waits 300 us); returns `want` less a sensor that
 * did not start or does not answer. */
static unsigned system_start(unsigned want)
{
#ifdef SYSTEM_TEMPERATURE
    bool chip = want & (1u << S_TEMP);
    if (!chip && s_chip_sensor) {
        sensor_stop();
    } else if (chip && !s_chip_sensor) {
        temperature_sensor_config_t range = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&range, &s_chip_sensor) != ESP_OK) s_chip_sensor = NULL;
        else if (temperature_sensor_enable(s_chip_sensor) != ESP_OK) {
            temperature_sensor_uninstall(s_chip_sensor);
            s_chip_sensor = NULL;
        } else if (!sensor_answers()) {
            sensor_stop();
        }
    }
    return s_chip_sensor ? want : want & ~(1u << S_TEMP);
#else
    return want & ~(1u << S_TEMP);
#endif
}

/* The idle tasks' run time summed over the cores, and the run-time clock times the cores; false where none is counted. */
static bool cpu_counters(uint32_t *idle, uint32_t *capacity)
{
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    *idle = 0;
    for (BaseType_t core = 0; core < configNUMBER_OF_CORES; core++) *idle += (uint32_t) ulTaskGetIdleRunTimeCounterForCore(core);
    *capacity = (uint32_t) portGET_RUN_TIME_COUNTER_VALUE() * configNUMBER_OF_CORES;
    return true;
#else
    (void) idle, (void) capacity;
    return false;
#endif
}

/* One system figure but the load; false: none this time, and the key keeps what it had. */
static bool system_read(unsigned key, int32_t *value)
{
    switch (key) {
    case S_HEAP: *value = (int32_t) heap_caps_get_free_size(MALLOC_CAP_INTERNAL); return true;
    case S_HEAP_MIN: *value = (int32_t) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL); return true;
    case S_PSRAM: *value = (int32_t) heap_caps_get_free_size(MALLOC_CAP_SPIRAM); return true;
    case S_PSRAM_MIN: *value = (int32_t) heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM); return true;
    case S_BLOCK: *value = (int32_t) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL); return true;   /* walks the heap, interrupts masked */
#ifdef SYSTEM_TEMPERATURE
    case S_TEMP: {
        float degrees;
        if (!s_chip_sensor || temperature_sensor_get_celsius(s_chip_sensor, &degrees) != ESP_OK) return false;
        *value = (int32_t) (degrees + (degrees < 0 ? -0.5f : 0.5f));
        return true;
    }
#endif
    default: return false;
    }
}
#elif defined(PANEL_GLOBALS_FIGURES)
/* The host's figures: test_panel_globals.c, which includes this file, defines these. */
static unsigned system_readable(void);
static unsigned system_start(unsigned want);
static bool cpu_counters(uint32_t *idle, uint32_t *capacity);
static bool system_read(unsigned key, int32_t *value);
#else
/* Any other host build (the e-paper rig) reads no system figure. */
static unsigned system_readable(void) { return 0; }
static unsigned system_start(unsigned want) { return want & ~(1u << S_TEMP); }
static bool cpu_counters(uint32_t *idle, uint32_t *capacity) { (void) idle, (void) capacity; return false; }
static bool system_read(unsigned key, int32_t *value) { (void) key; (void) value; return false; }
#endif

/* The counters at one reader's last sample: the screen's g.sys.cpu and health each keep one. @req DEV-56 */
typedef struct { uint32_t idle, capacity; } cpu_baseline_t;
static cpu_baseline_t s_screen_cpu, s_health_cpu[2];   /* [published]: up/health's, the console's; capacity 0: no sample yet */

/* The cores' load in percent since `was`, which moves to now; false at a reader's first sample. */
static bool cpu_load(cpu_baseline_t *was, int32_t *percent)
{
    uint32_t idle, capacity;
    if (!cpu_counters(&idle, &capacity)) return false;
    uint32_t hundredth = (capacity - was->capacity) / 100u, idled = idle - was->idle;
    bool primed = was->capacity != 0;
    *was = (cpu_baseline_t) { idle, capacity ? capacity : 1 };
    if (!primed || !hundredth) return false;
    *percent = idled / hundredth >= 100 ? 0 : 100 - (int32_t) (idled / hundredth);
    return true;
}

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

/* The wanted system keys, read now; a figure that did not move is no patch. */
static void feed_system(unsigned want)
{
    for (unsigned key = 0; key < S_N; key++) {
        int32_t value;
        if (!(want & (1u << key))) continue;
        if (key == S_CPU ? cpu_load(&s_screen_cpu, &value) : system_read(key, &value)) lumilang_value_set_number(SYSTEM_KEY[key], value);
    }
}

/* Feed now and say when next: every second while g.time.second or a system key is declared, else just past the minute. */
static void feed_and_plan(void)
{
    int64_t ms;
    bool valid = s_clock(&ms);
    unsigned want = wanted_of(KEY, K_N);
    feed(want, valid, ms);
    feed_battery(wanted_of(BATTERY_KEY, B_N));
    feed_system(s_system_want);
    bool each_second = s_system_want || (want & (1u << K_SECOND));
    s_period = each_second ? 1000 : !want ? 0 : (uint32_t) (60000 - ms % 60000) + 20;
    s_due = s_period ? ms + s_period : 0;
}

/* Starts what `want` needs; a sensor that would not start is unreadable for the rest of the boot, never tried again. */
static unsigned start_or_drop(unsigned want)
{
    unsigned started = system_start(want);
    s_system_readable &= ~(want & ~started);
    return started;
}

/* The wanted set changed, before the build that reads it: the system keys are looked up here, never each tick. */
static void on_want(void)
{
    s_system_want = start_or_drop(wanted_of(SYSTEM_KEY, S_N) & s_system_readable);
    if (!(s_system_want & (1u << S_CPU))) s_screen_cpu.capacity = 0;   /* declared again, it counts from a new first sample */
    feed_and_plan();
}

void panel_globals_health(panel_health_figures_t *figures, bool published)
{
    *figures = (panel_health_figures_t) { 0 };
    if ((s_system_readable & (1u << S_CPU)) && cpu_load(&s_health_cpu[published], &figures->cpu)) figures->have |= PANEL_HEALTH_CPU;
    if ((s_system_readable & (1u << S_PSRAM)) && system_read(S_PSRAM, &figures->psram) && system_read(S_PSRAM_MIN, &figures->psram_min))
        figures->have |= PANEL_HEALTH_PSRAM;
    bool held = s_system_want & (1u << S_TEMP);
    if (!(s_system_readable & (1u << S_TEMP)) || !(held || start_or_drop(s_system_want | 1u << S_TEMP) & (1u << S_TEMP))) return;
    if (system_read(S_TEMP, &figures->temperature)) figures->have |= PANEL_HEALTH_TEMPERATURE;
    if (!held) system_start(s_system_want);
}

uint32_t panel_globals_period(void) { return s_period; }

void panel_globals_due_now(void)
{
    if (s_due) s_due = 1;
}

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
    for (int key = 0; key < S_N; key++) lumilang_value_clear(SYSTEM_KEY[key]);
    s_system_readable = system_readable();
    s_system_want = 0;
    s_screen_cpu.capacity = 0;
    lumilang_values_on_want(on_want);   /* before the build that changed the wanted set: it reads these */
}
