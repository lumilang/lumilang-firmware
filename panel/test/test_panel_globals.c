/*
 * The globals' injector (UI-89, HA-40, UI-125, UI-164) on a fake clock, a fake cell and fake system figures: it feeds
 * only what the document on the glass declares, runs no timer for a document with none, and a key nothing reads moves
 * nothing. Health's figures (DEV-56) on the same fakes.
 * @req UI-89 @req HA-40 @req UI-125 @req UI-164 @req UI-183 @req PWR-10 @req DEV-56
 *
 *     python3 panel/test/test_panel_globals.py
 */
#include <stdlib.h>

#include "lumilang_records_rig.h"
#define PANEL_GLOBALS_FIGURES
#include "panel_globals.c"   /* the injector itself, its port swapped for the fake clock below */
#include "power_battery.c"   /* the sensing the boards below are read through */

bool panel_time_now(time_t *out) { (void) out; return false; }

static bool s_paper;
bool panel_display_is_epd(void) { return s_paper; }

static int64_t s_ms;
static bool s_synced = true;
static int s_fires;
static char got[256];

static bool fake_now(int64_t *ms) { *ms = s_ms; return s_synced; }

/* The board's system figures, as panel_globals.c reads them on a chip: what this board can read, each read counted. */
static unsigned s_readable;
static unsigned s_started;
static int s_starts;
static unsigned s_refused;   /* what the board's system_start() cannot start, a sensor that never answers */
static int32_t s_figure[S_FIGURES];
static int s_reads;
static unsigned system_readable(void) { return s_readable; }
static unsigned system_start(unsigned want)
{
    s_starts++;
    s_started = want & ~s_refused;
    return s_started;
}
static bool system_read(unsigned key, int32_t *value)
{
    s_reads++;
    *value = s_figure[key];
    return key != S_TEMP || (s_started & (1u << S_TEMP));   /* the chip's sensor reads only while started */
}

/* One core busy the first half of every second of the clock and idle the second: 50 % over any whole second. */
static bool cpu_counters(uint32_t *idle, uint32_t *capacity)
{
    uint64_t ms = (uint64_t) s_ms, past = ms % 1000;
    *idle = (uint32_t) ((ms / 1000 * 500 + (past > 500 ? past - 500 : 0)) * 1000);
    *capacity = (uint32_t) (ms * 1000);
    return true;
}

/* `seconds` of wall clock in the UI loop's 100 ms steps, the injector serviced at each, as main.c does. */
static void run_clock(int seconds)
{
    for (int step = 0; step < seconds * 10; step++) {
        s_ms += 100;
        s_fires += panel_globals_service();
    }
}

static int patches(void)
{
    int n;
    return lumilang_values_debug(&n);
}

static const char *DECL(const char *globals, const char *text)
{
    static char doc[512];
    snprintf(doc, sizeof doc, "{\"lumilang\":1,\"id\":\"t\",\"globals\":{%s},\"root\":{\"type\":\"label\",\"id\":\"l\","
             "\"text\":\"{%s}\"}}", globals, text);
    return doc;
}

static void open_doc(const char *doc)
{
    lumilang_report_t rep;
    world();
    s_ms = 1759399200000LL + 500;   /* 2025-10-02 10:00:00.5 UTC */
    s_fires = 0;
    s_synced = true;
    s_paper = false;
    s_reads = 0;
    panel_globals_battery(&(panel_battery_t) { .shown = PANEL_BATTERY_NONE });
    panel_globals_init(fake_now);
    rig_load(doc, NULL, &rep);
}

static void an_hour_document_patches_once_an_hour(void)
{
    open_doc(DECL("\"g.time.hour\":12", "g.time.hour"));
    int before = patches(), builds = lumilang_builds_debug();
    run_clock(3600);
    const char *hour = rig_text("l");
    snprintf(got, sizeof got, "hour \"%s\", %d patches, %d timer callbacks, period %u ms", hour,
             patches() - before, s_fires, (unsigned) panel_globals_period());
    expect("binding only g.time.hour, an hour of seconds is one patch and a minute timer, no seconds",
           patches() - before == 1 && s_fires <= 61 && panel_globals_period() > 1000 && !strcmp(hour, "11") && lumilang_builds_debug() == builds);
}

static void a_document_without_globals_runs_no_timer(void)
{
    open_doc("{\"lumilang\":1,\"id\":\"p\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}");
    run_clock(3600);
    snprintf(got, sizeof got, "%d timer callbacks, period %u", s_fires, (unsigned) panel_globals_period());
    expect("a document that declares no time global costs no feeding at all", s_fires == 0 && panel_globals_period() == 0);
}

static void seconds_tick_only_while_declared(void)
{
    lumilang_report_t rep;
    open_doc(DECL("\"g.time.second\":0", "g.time.second"));
    int before = patches();
    run_clock(10);
    int ticking = patches() - before;
    uint32_t was = panel_globals_period();
    lumilang_load(DECL("\"g.time.minute\":0", "g.time.minute"), NULL, &rep);
    snprintf(got, sizeof got, "%d patches in 10 s at %u ms; then period %u", ticking, (unsigned) was, (unsigned) panel_globals_period());
    expect("g.time.second is a 1 s timer only while a document declares it",
           ticking == 10 && was == 1000 && panel_globals_period() > 1000);
}

static void before_a_sync_only_valid_is_fed(void)
{
    open_doc("{\"lumilang\":1,\"id\":\"v\",\"globals\":{\"g.time.hour\":12,\"g.time.valid\":0},\"root\":{\"type\":\"col\","
          "\"children\":[{\"type\": \"label\", \"id\": \"h\", \"text\": \"{g.time.hour}\"},"
          "{\"type\": \"label\", \"id\": \"v\", \"text\": \"{g.time.valid}\"}]}}");
    s_synced = false;
    run_clock(120);
    snprintf(got, sizeof got, "text \"%s\"", rig_all_text());
    expect("an unsynced clock shows the declared defaults and valid 0", strstr(rig_all_text(), "12") && strstr(rig_all_text(), "0"));
}

/* `keys` joined with commas, as test_panel_globals.py hands globals.json's. */
static const char *joined(const char *const *keys, int count, char *out, size_t size)
{
    out[0] = 0;
    for (int at = 0; at < count; at++) snprintf(out + strlen(out), size - strlen(out), "%s%s", at ? "," : "", keys[at]);
    return out;
}

static void the_table_is_the_contract(void)
{
    const char *want = getenv("GLOBALS_KEYS"), *battery = getenv("BATTERY_KEYS"), *system = getenv("SYSTEM_KEYS");
    char have[160], cells[100], figures[100];
    joined(KEY, K_N, have, sizeof have);
    joined(BATTERY_KEY, B_N, cells, sizeof cells);
    joined(SYSTEM_KEY, S_N, figures, sizeof figures);
    snprintf(got, sizeof got, "firmware %.36s / %.36s / %.36s, contract %.36s / %.36s / %.36s", have, cells, figures, want ? want : "-",
             battery ? battery : "-", system ? system : "-");
    expect("the injector's keys are globals.json's time, battery and system keys",
           want && !strcmp(want, have) && battery && !strcmp(battery, cells) && system && !strcmp(system, figures));
}

/* @req UI-164 ------------------------------------------------------------------------------------------------------ */

static void a_document_without_system_keys_reads_no_figure(void)
{
    s_readable = (1u << S_N) - 1;
    open_doc(DECL("\"g.time.minute\":0", "g.time.minute"));
    run_clock(600);
    int clock = s_reads;
    open_doc("{\"lumilang\":1,\"id\":\"p\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}");
    run_clock(600);
    snprintf(got, sizeof got, "%d reads beside a minute clock, %d with no globals, sensor %s, period %u", clock, s_reads,
             s_started ? "on" : "off", (unsigned) panel_globals_period());
    expect("a document that declares no system key reads no system figure and starts no sensor",
           clock == 0 && s_reads == 0 && !s_started && panel_globals_period() == 0);
}

static void system_keys_ride_the_clock_pass_once_a_second(void)
{
    s_readable = (1u << S_N) - 1;
    open_doc("{\"lumilang\":1,\"id\":\"m\",\"globals\":{\"g.sys.heap\":0,\"g.sys.temp\":0,\"g.time.second\":0},"
             "\"root\":{\"type\":\"col\",\"children\":[{\"type\": \"label\", \"id\": \"h\", \"text\": \"{g.sys.heap}\"},"
             "{\"type\": \"label\", \"id\": \"t\", \"text\": \"{g.sys.temp}\"},{\"type\": \"label\", \"id\": \"s\", \"text\": \"{g.time.second}\"}]}}");
    int before = patches();
    for (int second = 0; second < 10; second++) {
        s_figure[S_HEAP] = 100000 + second;
        s_figure[S_TEMP] = 41;
        run_clock(1);
    }
    int ticking = patches() - before;
    char heap[16];
    snprintf(heap, sizeof heap, "%s", rig_text("h"));
    snprintf(got, sizeof got, "%d patches in 10 s, %d reads, heap \"%s\", temp \"%s\", sensor 0x%x, period %u", ticking, s_reads, heap,
             rig_text("t"), s_started, (unsigned) panel_globals_period());
    expect("declared system keys are fed once a second in the clock's patch pass, and only they are read",
           ticking == 10 && s_reads <= 2 * 11 && !strcmp(heap, "100009") && !strcmp(rig_text("t"), "41")
           && s_started == (1u << S_HEAP | 1u << S_TEMP) && panel_globals_period() == 1000);
}

static void an_unmoved_figure_makes_no_patch(void)
{
    s_readable = (1u << S_N) - 1;
    open_doc(DECL("\"g.sys.heap_min\":0", "g.sys.heap_min"));
    s_figure[S_HEAP_MIN] = 90000;
    run_clock(1);
    int before = patches();
    run_clock(30);
    snprintf(got, sizeof got, "%d patches in 30 s of an unmoved figure, %d reads", patches() - before, s_reads);
    expect("a system figure that did not move makes no patch", patches() == before && s_reads >= 30);
}

static void a_figure_this_board_lacks_stays_cleared(void)
{
    s_readable = 1u << S_HEAP | 1u << S_HEAP_MIN | 1u << S_BLOCK;   /* no PSRAM, no sensor, no run-time count */
    open_doc("{\"lumilang\":1,\"id\":\"c\",\"globals\":{\"g.sys.psram\":7,\"g.sys.temp\":8,\"g.sys.cpu\":9},"
             "\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"{g.sys.psram} {g.sys.temp} {g.sys.cpu}\"}}");
    s_figure[S_PSRAM] = s_figure[S_TEMP] = s_figure[S_CPU] = 55;
    run_clock(10);
    snprintf(got, sizeof got, "shows \"%s\", %d reads, sensor 0x%x, period %u", rig_text("l"), s_reads, s_started,
             (unsigned) panel_globals_period());
    expect("PSRAM, the chip's temperature and the load stay cleared where the board has none, and nothing ticks for them",
           !strcmp(rig_text("l"), "7 8 9") && s_reads == 0 && !s_started && panel_globals_period() == 0);
}

/* @req DEV-56 ------------------------------------------------------------------------------------------------------ */

static void health_and_the_screen_keep_their_own_load(void)
{
    s_readable = (1u << S_N) - 1;
    open_doc(DECL("\"g.sys.cpu\":7", "g.sys.cpu"));   /* the screen samples at each x.5 s */
    s_health_cpu[0] = s_health_cpu[1] = (cpu_baseline_t) { 0 };
    int lines = 0, console_fifty = 0, published_fifty = 0, feeds = 0, screen_fifty = 0;
    panel_health_figures_t figures;
    for (int step = 0; step < 100; step++) {
        s_ms += 100;
        if (panel_globals_service()) {
            feeds++;
            screen_fifty += !strcmp(rig_text("l"), "50");
        }
        if (s_ms % 1000 == 0) {   /* the console's line at each whole second */
            panel_globals_health(&figures, false);
            lines++;
            console_fifty += (figures.have & PANEL_HEALTH_CPU) && figures.cpu == 50;
        } else if (s_ms % 1000 == 500) {   /* up/health's at each half, beside the screen's feed */
            panel_globals_health(&figures, true);
            published_fifty += (figures.have & PANEL_HEALTH_CPU) && figures.cpu == 50;
        }
    }
    snprintf(got, sizeof got, "screen 50 %% at %d of %d feeds, console 50 %% at %d of %d lines, up/health 50 %% at %d", screen_fifty, feeds,
             console_fifty, lines, published_fifty);
    expect("up/health, the console's health and a document's g.sys.cpu, sampled in turn, each read the load of their own interval",
           feeds == 10 && screen_fifty == 10 && lines == 10 && console_fifty == 9 && published_fifty == 9);
}

static void health_carries_only_what_the_board_reads(void)
{
    s_readable = 1u << S_HEAP | 1u << S_HEAP_MIN | 1u << S_BLOCK;   /* no PSRAM, no sensor, no run-time count */
    open_doc("{\"lumilang\":1,\"id\":\"p\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}");
    s_health_cpu[0] = (cpu_baseline_t) { 0 };
    panel_health_figures_t bare, first, full;
    panel_globals_health(&bare, false);
    run_clock(1);
    s_readable = (1u << S_N) - 1;
    s_system_readable = system_readable();   /* a board that has them all, as panel_globals_init() reads it */
    s_figure[S_PSRAM] = 4000000;
    s_figure[S_PSRAM_MIN] = 3500000;
    s_figure[S_TEMP] = 47;
    panel_globals_health(&first, false);
    run_clock(1);
    panel_globals_health(&full, false);
    snprintf(got, sizeof got, "bare 0x%x, first 0x%x, then 0x%x: cpu %d psram %d min %d temp %d", bare.have, first.have, full.have,
             (int) full.cpu, (int) full.psram, (int) full.psram_min, (int) full.temperature);
    expect("health reads no figure a board lacks, no load at its first sample, and every figure once it has them",
           bare.have == 0 && first.have == (PANEL_HEALTH_PSRAM | PANEL_HEALTH_TEMPERATURE)
           && full.have == (PANEL_HEALTH_CPU | PANEL_HEALTH_PSRAM | PANEL_HEALTH_TEMPERATURE) && full.cpu == 50
           && full.psram == 4000000 && full.psram_min == 3500000 && full.temperature == 47);
}

static void health_starts_a_sensor_only_no_document_holds(void)
{
    s_readable = (1u << S_N) - 1;
    s_figure[S_TEMP] = 39;
    panel_health_figures_t loose, held;
    open_doc(DECL("\"g.sys.heap\":0", "g.sys.heap"));
    int before = s_starts;
    panel_globals_health(&loose, true);
    int loose_starts = s_starts - before;
    unsigned after_loose = s_started;
    open_doc(DECL("\"g.sys.temp\":0", "g.sys.temp"));
    before = s_starts;
    panel_globals_health(&held, true);
    snprintf(got, sizeof got, "loose: temp %d, %d starts, left 0x%x; held: temp %d, %d starts, left 0x%x", (int) loose.temperature, loose_starts,
             after_loose, (int) held.temperature, s_starts - before, s_started);
    expect("health starts the chip's sensor for its reading and stops it after, and leaves one a document holds running",
           (loose.have & PANEL_HEALTH_TEMPERATURE) && loose.temperature == 39 && loose_starts == 2 && after_loose == 1u << S_HEAP
           && (held.have & PANEL_HEALTH_TEMPERATURE) && held.temperature == 39 && s_starts == before && s_started == 1u << S_TEMP);
}

/* QEMU's esp32s3 never finishes a conversion: such a sensor costs one start, then health and the glass go on without it. */
static void a_sensor_that_does_not_answer_is_dropped_for_the_boot(void)
{
    s_readable = (1u << S_N) - 1;
    s_refused = 1u << S_TEMP;
    s_figure[S_TEMP] = 39;
    open_doc(DECL("\"g.sys.heap\":0", "g.sys.heap"));
    panel_health_figures_t first, later;
    int before = s_starts, reads = s_reads;
    panel_globals_health(&first, true);
    int first_starts = s_starts - before;
    panel_globals_health(&later, true);
    panel_globals_health(&later, false);
    int later_starts = s_starts - before - first_starts;
    lumilang_report_t report;
    lumilang_load(DECL("\"g.sys.temp\":8", "g.sys.temp"), NULL, &report);
    run_clock(3);
    snprintf(got, sizeof got, "first 0x%x after %d start(s), later 0x%x after %d more, %d system reads; a document shows \"%s\"", first.have,
             first_starts, later.have, later_starts, s_reads - reads, rig_text("l"));
    expect("a sensor that does not answer drops temp from health and the glass for the boot, and is started once, never read",
           !(first.have & PANEL_HEALTH_TEMPERATURE) && !(later.have & PANEL_HEALTH_TEMPERATURE) && first_starts == 1
           && later_starts == 0 && !strcmp(rig_text("l"), "8"));
    s_refused = 0;
}

/* @req UI-125 ------------------------------------------------------------------------------------------------------ */

static panel_battery_t cell(uint8_t percent, uint8_t shown)
{
    return (panel_battery_t) { .present = true, .percent = percent, .state = 1, .alert = 0, .estimate = 1, .shown = shown };
}

static void take(uint8_t percent, uint8_t shown)
{
    panel_battery_t reading = cell(percent, shown);
    panel_globals_battery(&reading);
}

static const char *level_text(void) { return rig_text("l"); }

/* An LCD stays awake: one reading a second; the level moves in steps of 5 and at most once a minute. */
static void a_discharge_on_an_lcd_patches_a_step_at_a_time(void)
{
    open_doc(DECL("\"g.batt.level\":50", "g.batt.level"));
    take(100, PANEL_BATTERY_NONE);
    int before = patches();
    for (int percent = 100; percent >= 0; percent--) {
        s_ms += 61000;
        take((uint8_t) percent, PANEL_BATTERY_NONE);
    }
    int discharge = patches() - before;
    char last[8];
    snprintf(last, sizeof last, "%s", level_text());
    take(80, PANEL_BATTERY_NONE);   /* charged again within the minute */
    char held[8];
    snprintf(held, sizeof held, "%s", level_text());
    s_ms += 61000;
    take(80, PANEL_BATTERY_NONE);
    snprintf(got, sizeof got, "%d patches for 100..0 %%, ends at \"%s\"; 80 %% within the minute shows \"%s\", after it \"%s\"",
             discharge, last, held, level_text());
    expect("a discharge from 100 to 0 % estimated from the voltage is at most 21 level patches on an LCD, a minute apart",
           discharge <= 21 && !strcmp(last, "0") && !strcmp(held, "0") && !strcmp(level_text(), "80") && panel_globals_battery_read());
}

/* An e-paper panel reads once per wake, before the first frame, and keeps the shown level in its RTC record. */
static void a_discharge_on_epaper_draws_a_step_at_a_time(void)
{
    uint16_t record = PANEL_BATTERY_NONE;
    char shown[8] = "";
    int draws = 0, wakes = 0;
    for (int percent = 100; percent >= 0; percent--, wakes++) {
        take((uint8_t) percent, (uint8_t) record);
        open_doc(DECL("\"g.batt.level\":50", "g.batt.level"));   /* a wake: the record's level, then the first build */
        s_paper = true;
        take((uint8_t) percent, (uint8_t) record);
        draws += panel_globals_battery_glass() != record;
        record = panel_globals_battery_glass();
        snprintf(shown, sizeof shown, "%s", level_text());
    }
    snprintf(got, sizeof got, "%d wakes, %d with a new level, ends at \"%s\"", wakes, draws, shown);
    expect("a discharge from 100 to 0 % on e-paper is at most 11 level steps of 10, each drawn once",
           draws <= 11 && !strcmp(shown, "0") && (record & 0xFF) == 0);
}

static void a_document_without_battery_keys_moves_nothing(void)
{
    open_doc(DECL("\"g.time.hour\":12", "g.time.hour"));
    int before = patches();
    for (int percent = 100; percent >= 0; percent--) {
        s_ms += 61000;
        take((uint8_t) percent, PANEL_BATTERY_NONE);
    }
    snprintf(got, sizeof got, "%d patches, the glass %s", patches() - before, panel_globals_battery_read() ? "reads the battery" : "reads none");
    expect("a discharge while no document declares a battery key makes no patch, and the record notes the glass reads none",
           patches() == before && !panel_globals_battery_read());
}

static void a_board_without_a_cell_feeds_present_zero_only(void)
{
    open_doc("{\"lumilang\":1,\"id\":\"b\",\"globals\":{\"g.batt.present\":1,\"g.batt.level\":77,\"g.batt.state\":3,"
             "\"g.batt.alert\":2,\"g.batt.est\":2},\"root\":{\"type\":\"col\",\"children\":["
             "{\"type\": \"label\", \"id\": \"p\", \"text\": \"{g.batt.present}\"},{\"type\": \"label\", \"id\": \"l\", \"text\": \"{g.batt.level}\"},"
             "{\"type\": \"label\", \"id\": \"s\", \"text\": \"{g.batt.state}\"},{\"type\": \"label\", \"id\": \"a\", \"text\": \"{g.batt.alert}\"},"
             "{\"type\": \"label\", \"id\": \"e\", \"text\": \"{g.batt.est}\"}]}}");
    panel_globals_battery(&(panel_battery_t) { .shown = PANEL_BATTERY_NONE });
    char shown[5][8];   /* rig_text() reuses one buffer: each copied before the next read */
    const char *const IDS[5] = { "p", "l", "s", "a", "e" };
    for (int label = 0; label < 5; label++) snprintf(shown[label], sizeof shown[label], "%s", rig_text(IDS[label]));
    snprintf(got, sizeof got, "present %s, level %s, state %s, alert %s, est %s; glass 0x%04x", shown[0], shown[1], shown[2],
             shown[3], shown[4], (unsigned) panel_globals_battery_glass());
    expect("a board that measures no cell feeds g.batt.present 0, and the other four show the document's defaults",
           !strcmp(shown[0], "0") && !strcmp(shown[1], "77") && !strcmp(shown[2], "3") && !strcmp(shown[3], "2") &&
           !strcmp(shown[4], "2") && panel_globals_battery_glass() == PANEL_BATTERY_NONE);
}

/* The RTC record holds the glass's battery: a wake whose reading lands on the same step may skip its build, one whose
 * step moved may not, and a wake whose read failed shows what the record says. */
/* A pin the fake ADC reads: `jitter` millivolts either side of `millivolts`, alternating. */
typedef struct { uint32_t millivolts, jitter; unsigned reads; } pin_t;

static bool pin_read(void *context, int adc, uint32_t *millivolts)
{
    pin_t *pin = context;
    (void) adc;
    *millivolts = pin->millivolts + (pin->reads++ % 2 ? pin->jitter : 0);
    return true;
}

static void pin_enable(void *context, int pin, bool on) { (void) context; (void) pin; (void) on; }
static void pin_wait(void *context, uint32_t milliseconds) { (void) context; (void) milliseconds; }

/* What power_sleep.c makes of a reading: present only when a cell was read. The document hides its battery on present 0, as the home screen does. */
static const char *shown_for(bool read, uint8_t percent)
{
    open_doc("{\"lumilang\":1,\"id\":\"h\",\"globals\":{\"g.batt.present\":0,\"g.batt.level\":0},\"root\":{\"type\":\"col\",\"children\":["
             "{\"type\":\"label\",\"id\":\"b\",\"hidden\":\"{g.batt.present == 0}\",\"text\":\"bat {g.batt.level}\"},"
             "{\"type\":\"label\",\"id\":\"t\",\"text\":\"home\"}]}}");
    panel_globals_battery(&(panel_battery_t) { .present = read, .percent = percent, .state = 1, .estimate = 1, .shown = PANEL_BATTERY_NONE });
    return strstr(rig_all_text(), "bat") ? rig_all_text() : "nothing";
}

static void an_adc_pin_with_no_cell_draws_no_battery(void)
{
    power_battery_pins_t pins = { 1, 200, -1, POWER_CHEMISTRY_LIPO };
    struct { const char *board; pin_t pin; bool shown; } adc[] = {
        { "an ADC pin pulled to 0 V", { 0, 0, 0 }, false },
        { "a floating ADC pin at 20 mV", { 20, 5, 0 }, false },
        { "a floating ADC pin drifting between 1.0 and 1.5 V", { 1000, 500, 0 }, false },
        { "an ADC pin at the 3.3 V rail", { 3100, 0, 0 }, false },
        { "an ADC pin on a 3.8 V cell through the divider", { 1900, 6, 0 }, true },
    };
    char seen[160] = "";
    bool all = true;
    for (size_t board = 0; board < sizeof adc / sizeof adc[0]; board++) {
        power_battery_io_t io = { &adc[board].pin, pin_enable, pin_wait, pin_read };
        uint16_t millivolts = 0;
        bool read = power_battery_sample(&pins, &io, &millivolts);
        bool drawn = strcmp(shown_for(read, read ? power_battery_percent(pins.chemistry, millivolts) : 0), "nothing") != 0;
        all &= drawn == adc[board].shown;
        if (drawn != adc[board].shown) snprintf(seen + strlen(seen), sizeof seen - strlen(seen), "%s draws %s; ", adc[board].board, drawn ? "a battery" : "none");
    }
    snprintf(got, sizeof got, "%s", seen[0] ? seen : "every board draws what it has");
    expect("an ADC pin with no cell (0 V, 20 mV, drifting, at the rail) draws no battery, and one on a cell draws it", all);
}

static void a_step_while_asleep_is_drawn_at_the_next_wake(void)
{
    open_doc(DECL("\"g.batt.level\":50", "g.batt.level"));
    s_paper = true;
    take(95, PANEL_BATTERY_NONE);
    uint16_t record = panel_globals_battery_glass();
    open_doc(DECL("\"g.batt.level\":50", "g.batt.level"));
    s_paper = true;
    take(93, (uint8_t) record);
    bool held = panel_globals_battery_glass() == record;
    open_doc(DECL("\"g.batt.level\":50", "g.batt.level"));
    s_paper = true;
    take(91, (uint8_t) record);
    uint16_t moved = panel_globals_battery_glass();
    panel_battery_t kept = panel_globals_battery_of_glass(moved);
    snprintf(got, sizeof got, "95 %% records 0x%04x; 93 %% %s; 91 %% gives 0x%04x, shown \"%s\"; read back %d %u %u %u %u", (unsigned) record,
             held ? "holds it" : "moved", (unsigned) moved, level_text(), kept.present, kept.percent, kept.state, kept.alert, kept.estimate);
    expect("a step that moved while the panel slept is a new glass at the next wake, one that did not is the same",
           (record & 0xFF) == 100 && held && (moved & 0xFF) == 90 && !strcmp(level_text(), "90") && kept.present &&
           kept.percent == 90 && kept.state == 1 && kept.estimate == 1);
}

static void the_level_moves_past_its_boundary_by_the_margin(void)
{
    static const struct { uint8_t shown, percent, estimate; bool paper; uint8_t level; } CASES[] = {
        {50, 52, 0, false, 50}, {50, 53, 0, false, 53}, {50, 48, 0, false, 50}, {50, 47, 0, false, 47},   /* steps of 1 */
        {50, 54, 1, false, 50}, {50, 55, 1, false, 55}, {50, 46, 1, false, 50}, {50, 45, 1, false, 45},   /* of 5 */
        {50, 57, 1, true, 50},  {50, 58, 1, true, 60},  {50, 43, 1, true, 50},  {50, 42, 1, true, 40},    /* of 10 */
        {PANEL_BATTERY_NONE, 97, 1, false, 95}, {PANEL_BATTERY_NONE, 98, 1, false, 100}, {55, 54, 1, true, 50},
        {100, 100, 1, true, 100},                                                                          /* a new grid */
    };
    int wrong = -1;
    for (int at = 0; at < (int) (sizeof CASES / sizeof *CASES) && wrong < 0; at++)
        if (panel_battery_level(CASES[at].shown, CASES[at].percent, CASES[at].estimate, CASES[at].paper) != CASES[at].level) wrong = at;
    snprintf(got, sizeof got, "first wrong case %d", wrong);
    expect("a step moves once the reading passes its boundary by 2 points, 3 on e-paper", wrong < 0);
}

/* SNTP may step the clock back: the next feed is re-planned, not an hour away. */
static void a_clock_stepped_back_still_feeds(void)
{
    open_doc(DECL("\"g.time.minute\":0", "g.time.minute"));
    run_clock(30);
    s_ms -= 3600 * 1000;
    int before = s_fires;
    run_clock(2);
    snprintf(got, sizeof got, "%d feeds in the 2 s after an hour step back", s_fires - before);
    expect("a clock stepped back is fed again at once", s_fires - before >= 1);
}

/* A zone set while a minute document runs moves the hour without moving the clock: it is fed at the next service. */
static void a_zone_change_feeds_at_once(void)
{
    open_doc(DECL("\"g.time.hour\":0", "g.time.hour"));
    run_clock(2);
    int before = s_fires;
    panel_globals_due_now();
    run_clock(1);
    snprintf(got, sizeof got, "%d feeds in the second after the zone changed", s_fires - before);
    expect("a zone change is fed at once, not at the next minute", s_fires - before == 1);
}

/* The zone from Home Assistant reaches setenv(): only a POSIX rule's characters, under 64 bytes. @req HA-40 */
static void a_zone_is_a_posix_rule_or_refused(void)
{
    bool ok = panel_time_zone_ok("CET-1CEST,M3.5.0,M10.5.0/3") && panel_time_zone_ok("<+1030>-10:30<+11>-11,M10.1.0,M4.1.0")
              && panel_time_zone_ok("UTC0");
    bool bad = panel_time_zone_ok("") || panel_time_zone_ok(NULL) || panel_time_zone_ok("CET%s") || panel_time_zone_ok("a b")
               || panel_time_zone_ok("XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX");
    snprintf(got, sizeof got, "rules taken %d, others taken %d", ok, bad);
    expect("a POSIX rule is taken and anything else refused", ok && !bad);
}

/* An ignored set's cost on this host, for the PR. */
static void an_ignored_set_costs(void)
{
    open_doc(DECL("\"g.time.hour\":12", "g.time.hour"));
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int set = 0; set < 1000000; set++) lumilang_value_set_number("g.time.minute", set & 1);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 1e6;
    int r = lumilang_values_apply();
    snprintf(got, sizeof got, "%.1f ns a set of an undeclared key on this host; apply %d", ns, r);
    expect("a million sets of a key nothing declares patch nothing", r == 0);
    printf("        %s\n", got);   /* the figure the PR quotes */
}

RUN_ALL(an_hour_document_patches_once_an_hour, a_document_without_globals_runs_no_timer,
        seconds_tick_only_while_declared, before_a_sync_only_valid_is_fed, the_table_is_the_contract,
        a_document_without_system_keys_reads_no_figure, system_keys_ride_the_clock_pass_once_a_second,
        an_unmoved_figure_makes_no_patch, a_figure_this_board_lacks_stays_cleared,
        health_and_the_screen_keep_their_own_load, health_carries_only_what_the_board_reads,
        health_starts_a_sensor_only_no_document_holds, a_sensor_that_does_not_answer_is_dropped_for_the_boot,
        a_zone_is_a_posix_rule_or_refused, a_clock_stepped_back_still_feeds, a_zone_change_feeds_at_once,
        a_discharge_on_an_lcd_patches_a_step_at_a_time, a_discharge_on_epaper_draws_a_step_at_a_time,
        a_document_without_battery_keys_moves_nothing, a_board_without_a_cell_feeds_present_zero_only,
        an_adc_pin_with_no_cell_draws_no_battery,
        a_step_while_asleep_is_drawn_at_the_next_wake, the_level_moves_past_its_boundary_by_the_margin,
        an_ignored_set_costs)
