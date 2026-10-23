/*
 * The globals' injector (UI-89, HA-40, UI-125) on a fake clock and a fake cell: it feeds only what the document on the
 * glass declares, runs no timer for a document with none, and a key nothing reads moves nothing.
 * @req UI-89 @req HA-40 @req UI-125
 *
 *     python3 panel/test/test_panel_globals.py
 */
#include <stdlib.h>

#include "lumilang_test_util.h"
#include "panel_globals.c"   /* the injector itself, its port swapped for the fake clock below */

bool panel_time_now(time_t *out) { (void) out; return false; }

static bool s_paper;
bool panel_display_is_epd(void) { return s_paper; }

static int64_t s_ms;
static bool s_synced = true;
static int s_fires;
static char got[256];

static bool fake_now(int64_t *ms) { *ms = s_ms; return s_synced; }

/* `seconds` of wall clock in the UI loop's 100 ms steps, the injector serviced at each, as main.c does. */
static void run_clock(int seconds)
{
    for (int i = 0; i < seconds * 10; i++) {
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
             "\"text\":{\"$\":\"%s\"}}}", globals, text);
    return doc;
}

static void open_doc(const char *doc)
{
    lumilang_report_t rep;
    world();
    lvmock_defer_async(true);
    s_ms = 1759399200000LL + 500;   /* 2025-10-02 10:00:00.5 UTC */
    s_fires = 0;
    s_synced = true;
    s_paper = false;
    panel_globals_battery(&(panel_battery_t) { .shown = PANEL_BATTERY_NONE });
    panel_globals_init(fake_now);
    render(doc, NULL, &rep);
}

static void an_hour_document_patches_once_an_hour(void)
{
    open_doc(DECL("\"g.time.hour\":12", "g.time.hour"));
    int before = patches();
    render_t was = { .screen_before = lvmock_serial(lv_screen_active()) };
    lvmock_trace_reset();
    run_clock(3600);
    was.created = lvmock_created();
    was.screen_after = lvmock_serial(lv_screen_active());
    const char *hour = lv_label_get_text(by_id(lv_screen_active(), "l"));
    snprintf(got, sizeof got, "hour \"%s\", %d patches, %d timer callbacks, period %u ms", hour,
             patches() - before, s_fires, (unsigned) panel_globals_period());
    expect("binding only g.time.hour, an hour of seconds is one patch and a minute timer, no seconds",
           patches() - before == 1 && s_fires <= 61 && panel_globals_period() > 1000 && !strcmp(hour, "11") && !rebuilt(&was));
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
          "\"children\":[{\"type\":\"label\",\"id\":\"h\",\"text\":{\"$\":\"g.time.hour\"}},"
          "{\"type\":\"label\",\"id\":\"v\",\"text\":{\"$\":\"g.time.valid\"}}]}}");
    s_synced = false;
    run_clock(120);
    snprintf(got, sizeof got, "text \"%s\"", lvmock_all_text(lv_screen_active()));
    expect("an unsynced clock shows the declared defaults and valid 0", strstr(lvmock_all_text(lv_screen_active()), "12") &&
           strstr(lvmock_all_text(lv_screen_active()), "0"));
}

static void the_table_is_the_contract(void)
{
    const char *want = getenv("GLOBALS_KEYS"), *battery = getenv("BATTERY_KEYS");   /* globals.json's, from test_panel_globals.py */
    char have[160] = "", cells[100] = "";
    for (int k = 0; k < K_N; k++) {
        if (k) strcat(have, ",");
        strcat(have, KEY[k]);
    }
    for (int at = 0; at < B_N; at++) {
        if (at) strcat(cells, ",");
        strcat(cells, BATTERY_KEY[at]);
    }
    snprintf(got, sizeof got, "firmware %.50s / %.50s, contract %.50s / %.50s", have, cells, want ? want : "-", battery ? battery : "-");
    expect("the injector's keys are globals.json's time and battery keys", want && !strcmp(want, have) && battery && !strcmp(battery, cells));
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

static const char *level_text(void) { return lv_label_get_text(by_id(lv_screen_active(), "l")); }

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
             "{\"type\":\"label\",\"id\":\"p\",\"text\":{\"$\":\"g.batt.present\"}},{\"type\":\"label\",\"id\":\"l\",\"text\":{\"$\":\"g.batt.level\"}},"
             "{\"type\":\"label\",\"id\":\"s\",\"text\":{\"$\":\"g.batt.state\"}},{\"type\":\"label\",\"id\":\"a\",\"text\":{\"$\":\"g.batt.alert\"}},"
             "{\"type\":\"label\",\"id\":\"e\",\"text\":{\"$\":\"g.batt.est\"}}]}}");
    panel_globals_battery(&(panel_battery_t) { .shown = PANEL_BATTERY_NONE });
    lv_obj_t *screen = lv_screen_active();
    snprintf(got, sizeof got, "present %s, level %s, state %s, alert %s, est %s; glass 0x%04x", lv_label_get_text(by_id(screen, "p")),
             lv_label_get_text(by_id(screen, "l")), lv_label_get_text(by_id(screen, "s")), lv_label_get_text(by_id(screen, "a")),
             lv_label_get_text(by_id(screen, "e")), (unsigned) panel_globals_battery_glass());
    expect("a board that measures no cell feeds g.batt.present 0, and the other four show the document's defaults",
           !strcmp(lv_label_get_text(by_id(screen, "p")), "0") && !strcmp(lv_label_get_text(by_id(screen, "l")), "77") &&
           !strcmp(lv_label_get_text(by_id(screen, "s")), "3") && !strcmp(lv_label_get_text(by_id(screen, "a")), "2") &&
           !strcmp(lv_label_get_text(by_id(screen, "e")), "2") && panel_globals_battery_glass() == PANEL_BATTERY_NONE);
}

/* The RTC record holds the glass's battery: a wake whose reading lands on the same step may skip its build, one whose
 * step moved may not, and a wake whose read failed shows what the record says. */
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
    for (int i = 0; i < 1000000; i++) lumilang_value_set_number("g.time.minute", i & 1);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 1e6;
    int r = lumilang_values_apply();
    snprintf(got, sizeof got, "%.1f ns a set of an undeclared key on this host; apply %d", ns, r);
    expect("a million sets of a key nothing declares patch nothing", r == 0);
    printf("        %s\n", got);   /* the figure the PR quotes */
}

RUN_ALL(an_hour_document_patches_once_an_hour, a_document_without_globals_runs_no_timer,
        seconds_tick_only_while_declared, before_a_sync_only_valid_is_fed, the_table_is_the_contract,
        a_zone_is_a_posix_rule_or_refused, a_clock_stepped_back_still_feeds,
        a_discharge_on_an_lcd_patches_a_step_at_a_time, a_discharge_on_epaper_draws_a_step_at_a_time,
        a_document_without_battery_keys_moves_nothing, a_board_without_a_cell_feeds_present_zero_only,
        a_step_while_asleep_is_drawn_at_the_next_wake, the_level_moves_past_its_boundary_by_the_margin,
        an_ignored_set_costs)
