/*
 * The time globals' injector (UI-89, HA-40) on a fake clock: it feeds only what the document on the glass
 * declares, runs no timer for a document with none, and a key nothing reads moves nothing.
 * @req UI-89 @req HA-40
 *
 *     python3 panel/test/test_panel_globals.py
 */
#include <stdlib.h>

#include "lumilang_test_util.h"
#include "panel_globals.c"   /* the injector itself, its port swapped for the fake clock below */

bool panel_time_now(time_t *out) { (void) out; return false; }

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
    return lumilang_global_debug(&n);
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
    lumilang_render(DECL("\"g.time.minute\":0", "g.time.minute"), NULL, &rep);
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
    const char *want = getenv("GLOBALS_KEYS");   /* globals.json's keys, from test_panel_globals.py */
    char have[160] = "";
    for (int k = 0; k < K_N; k++) {
        if (k) strcat(have, ",");
        strcat(have, KEY[k]);
    }
    snprintf(got, sizeof got, "firmware %.100s, contract %.100s", have, want ? want : "(not given)");
    expect("the injector's keys are globals.json's time keys", want && !strcmp(want, have));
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
    for (int i = 0; i < 1000000; i++) lumilang_global_set_num("g.time.minute", i & 1);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 1e6;
    int r = lumilang_global_apply();
    snprintf(got, sizeof got, "%.1f ns a set of an undeclared key on this host; apply %d", ns, r);
    expect("a million sets of a key nothing declares patch nothing", r == 0);
    printf("        %s\n", got);   /* the figure the PR quotes */
}

RUN_ALL(an_hour_document_patches_once_an_hour, a_document_without_globals_runs_no_timer,
        seconds_tick_only_while_declared, before_a_sync_only_valid_is_fed, the_table_is_the_contract,
        a_zone_is_a_posix_rule_or_refused, a_clock_stepped_back_still_feeds,
        an_ignored_set_costs)
