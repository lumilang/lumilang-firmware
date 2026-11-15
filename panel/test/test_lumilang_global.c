/*
 * Global state (UI-89): a document reads the host keys it declares in `globals`, a moved one is
 * patched in place, and a set nothing reads costs no patch, rebuild or redraw.
 * @req UI-89
 *
 *     python3 panel/test/test_lumilang_global.py
 */
#include <stdlib.h>

#include "lumilang_records_rig.h"

#define HOUR_DOC(extra) \
    "{\"lumilang\":1,\"id\":\"g\",\"globals\":{\"g.time.hour\":12,\"g.time.valid\":0}," extra \
    "\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\": \"label\", \"id\": \"h\", \"text\": \"{g.time.hour}\"}," \
    "{\"type\": \"label\", \"id\": \"v\", \"text\": \"{g.time.valid}\"}," \
    "{\"type\": \"label\", \"id\": \"s\", \"text\": \"{plain}\"}]}}"
static const char *DOC = HOUR_DOC("");
static const char *NIGHT =
    "{\"lumilang\":1,\"id\":\"n\",\"globals\":{\"g.time.hour\":12},\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"label\", \"id\": \"moon\", \"text\": \"moon\", \"hidden\": \"{g.time.hour < 18}\"}]}}";
static const char *TWO =
    "{\"lumilang\":1,\"id\":\"t\",\"globals\":{\"g.time.hour\":12,\"g.time.valid\":0},\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"label\", \"id\": \"h\", \"text\": \"{g.time.hour}\"},"
    "{\"type\": \"label\", \"id\": \"v\", \"text\": \"{g.time.valid}\"}]}}";
static const char *PLAIN =
    "{\"lumilang\": 1, \"id\": \"p\", \"root\": {\"type\": \"label\", \"id\": \"s\", \"text\": \"{plain}\"}}";
static const char *COMP =
    "{\"lumilang\":1,\"id\":\"c\",\"globals\":{\"g.time.hour\":12},"
    "\"components\":{\"clock\": {\"root\": {\"type\": \"label\", \"text\": \"{g.time.hour}\"}}},"
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"clock\",\"id\":\"c1\"}]}}";
static const char *LOOK =
    "{\"lumilang\":1,\"id\":\"l\",\"globals\":{\"g.time.hour\":12},\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"h\",\"text\":\"x\","
    "\"while\":[{\"state\": \"{g.time.hour > 15}\", \"opacity\": 40, \"duration\": 400, \"repeat\": -1}]}]}}";
static const char *SETTER =
    "{\"lumilang\":1,\"id\":\"w\",\"globals\":{\"g.time.hour\":12},\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"label\", \"id\": \"h\", \"text\": \"{g.time.hour}\"},"
    "{\"type\":\"button\",\"id\":\"b\",\"text\":\"x\",\"on\":{\"tap\":{\"set\":{\"g.time.hour\":3}}}}]}}";


static char got[256];
static int wants;
static void on_want(void) { wants++; lumilang_value_set_number("g.time.valid", 1); }

static const char *text(const char *id) { return rig_text(id); }

static void render(const char *doc, const char *state, lumilang_report_t *report) { rig_load(doc, state, report); }

static int patches(void)
{
    int n;
    return lumilang_values_debug(&n);
}

static void reset(void)
{
    world();
    lumilang_value_clear("g.time.hour");
    lumilang_value_clear("g.time.valid");
    lumilang_values_on_want(NULL);
}

static void a_declared_global_reads_its_default_until_the_host_feeds_it(void)
{
    lumilang_report_t rep;
    reset();
    render(DOC, "{\"plain\":\"p\",\"g.time.hour\":3}", &rep);
    snprintf(got, sizeof got, "hour \"%s\" valid \"%s\" ignored %d", text("h"), text("v"), rep.ignored_props);
    expect("a declared global with no host value shows its declared default, not a state key of that name",
           !strcmp(text("h"), "12") && !strcmp(text("v"), "0") && rep.ignored_props == 0);
}

static void a_moved_global_patches_in_place_once(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_load(DOC, "{\"plain\":\"p\"}", &rep);
    rig_run(rig_now() + 5);
    int before = patches(), builds = lumilang_builds_debug();
    lumilang_value_set_number("g.time.hour", 7);
    int r = lumilang_values_apply();
    int32_t straight_after = rig_width("h");   /* read before any frame: "12" was two digits wide */
    snprintf(got, sizeof got, "apply %d, hour \"%s\", builds +%d, patches +%d", r, text("h"), lumilang_builds_debug() - builds,
             patches() - before);
    expect("a moved global is patched into the widget bound to it, with no widget built",
           r == 1 && !strcmp(text("h"), "7") && lumilang_builds_debug() == builds && patches() == before + 1);
    rig_run(rig_now() + 5);
    snprintf(got, sizeof got, "width %d straight after the apply, %d after a frame", (int) straight_after, (int) rig_width("h"));
    expect("and the screen is laid out at once, so a dump straight after describes it", straight_after == rig_width("h"));
}

static void a_moved_global_reads_again_only_its_readers(void)
{
    lumilang_report_t report;
    uint32_t skipped_before, skipped, missed;
    reset();
    lumilang_load(TWO, NULL, &report);
    lumilang_value_set_number("g.time.hour", 7);
    lumilang_value_set_number("g.time.valid", 1);
    lumilang_values_apply();
    lumilang_keys_debug_counts(&skipped_before, &missed);
    lumilang_value_set_number("g.time.hour", 8);
    int applied = lumilang_values_apply();
    lumilang_keys_debug_counts(&skipped, &missed);
    snprintf(got, sizeof got, "apply %d, hour \"%s\", passed over %u", applied, text("h"), (unsigned) (skipped - skipped_before));
    expect("a moved global reads again only the record that reads it",
           applied == 1 && !strcmp(text("h"), "8") && !strcmp(text("v"), "1") && skipped - skipped_before == 1);
}

/* The ink `id` draws: each pixel's distance from the ground beside it, summed; a look that fades it lowers it. */
static long drawn_ink(const char *id)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return -1;
    uint16_t ground = rig_pixel(row.area.x2 + 1, row.area.y1);
    long ink = 0;
    for (int32_t y = row.area.y1; y <= row.area.y2; y++)
        for (int32_t x = row.area.x1; x <= row.area.x2; x++) {
            uint16_t pixel = rig_pixel(x, y);
            ink += labs((long) (pixel >> 11) - (ground >> 11)) + labs((long) (pixel >> 5 & 63) - (ground >> 5 & 63)) +
                   labs((long) (pixel & 31) - (ground & 31));
        }
    return ink;
}

static void a_moved_global_restates_the_looks_that_read_it(void)
{
    lumilang_report_t report;
    reset();
    lumilang_load(LOOK, NULL, &report);
    rig_run(rig_now() + 200);
    long idle = drawn_ink("h");
    lumilang_value_set_number("g.time.hour", 20);
    int applied = lumilang_values_apply();
    rig_run(rig_now() + 200);
    long faded = drawn_ink("h");
    snprintf(got, sizeof got, "apply %d, ink %ld before and %ld 200 ms after", applied, idle, faded);
    expect("a patched global starts the look whose condition it makes true", applied == 1 && idle > 0 && faded >= 0 && faded < idle);
}

static void a_feed_while_another_screen_shows_patches_nothing(void)
{
    lumilang_report_t report;
    reset();
    lumilang_load(DOC, "{\"plain\":\"p\"}", &report);
    rig_screen_other();
    int before = patches();
    lumilang_value_set_number("g.time.hour", 7);
    int applied = lumilang_values_apply();
    rig_run(rig_now() + 5);
    snprintf(got, sizeof got, "apply %d, patches +%d", applied, patches() - before);
    expect("a feed while the document's screen is not the one shown is no patch and no rebuild",
           applied == 0 && patches() == before);
}

static void a_set_nothing_reads_costs_nothing(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_load(DOC, "{\"plain\":\"p\"}", &rep);
    lumilang_value_set_number("g.time.hour", 7);
    lumilang_values_apply();
    rig_run(rig_now() + 5);
    int before = patches(), builds = lumilang_builds_debug();
    lumilang_value_set_number("g.time.hour", 7);        /* unchanged */
    lumilang_value_set_number("g.time.second", 41);     /* not declared */
    int r = lumilang_values_apply();
    int invalidated = rig_invalidated();
    snprintf(got, sizeof got, "apply %d, patches +%d, builds +%d, invalidated %d area(s)",
             r, patches() - before, lumilang_builds_debug() - builds, invalidated);
    expect("an unchanged or undeclared global is no patch, no build and no redraw",
           r == 0 && patches() == before && lumilang_builds_debug() == builds && !invalidated);
    snprintf(got, sizeof got, "hour %d second %d", lumilang_value_wanted("g.time.hour"),
             lumilang_value_wanted("g.time.second"));
    expect("the host can ask which keys the document on the glass wants",
           lumilang_value_wanted("g.time.hour") && !lumilang_value_wanted("g.time.second"));
}

static void the_host_hears_the_wanted_set_before_the_build_reads_it(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_load(PLAIN, "{\"plain\":\"p\"}", &rep);
    lumilang_values_on_want(on_want);
    wants = 0;
    lumilang_load(PLAIN, "{\"plain\":\"q\"}", &rep);
    int plain_wants = wants;
    lumilang_load(DOC, "{\"plain\":\"p\"}", &rep);
    snprintf(got, sizeof got, "callbacks: %d for a document with no globals, %d after; valid \"%s\"",
             plain_wants, wants, text("v"));
    expect("the want callback is silent for a document with no globals and runs before the build that wants one",
           plain_wants == 0 && wants == 1 && !strcmp(text("v"), "1"));
}

static void a_structural_flip_is_one_patch_pass(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_value_set_number("g.time.hour", 10);
    lumilang_load(NIGHT, NULL, &rep);
    lumilang_dump_record_t moon;
    bool day = !rig_record("moon", &moon);   /* hidden or not built: no shown row */
    lumilang_value_set_number("g.time.hour", 20);
    int r = lumilang_values_apply();
    rig_run(rig_now() + 5);
    bool shown = rig_record("moon", &moon);
    snprintf(got, sizeof got, "day hid it %d, apply %d, moon shown %d", day, r, shown);
    expect("a global that flips a `hidden` is one patch pass, as a state key's is", day && r == 1 && shown);
}

static void a_component_reads_the_global_unscoped(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_value_set_number("g.time.hour", 9);
    lumilang_load(COMP, NULL, &rep);
    snprintf(got, sizeof got, "text \"%s\"", rig_all_text());
    expect("inside a component a declared global is the host's, not `c1.g.time.hour`", strstr(rig_all_text(), "9") != NULL);
}

static void a_document_cannot_write_a_global(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_value_set_number("g.time.hour", 5);
    lumilang_load(SETTER, NULL, &rep);
    rig_finger_on("b", true, 4, 4, rig_now() + 10);
    rig_finger_on("b", false, 4, 4, rig_now() + 50);
    rig_run(rig_now() + 5);
    snprintf(got, sizeof got, "hour \"%s\"", text("h"));
    expect("a `set` naming a global is dropped: the host's value stays", !strcmp(text("h"), "5"));
}

static void the_registry_is_bounded_and_says_so(void)
{
    enum { slots = 19 };   /* LUMILANG_GLOBAL_MAX, which stays inside lumilang.c */
    static char keys[slots + 4][8];   /* a slot keeps its setter's key: these outlive the registry */
    reset();
    int taken = 0, had;
    bool quoted = lumilang_value_set_number("g.\"q", 1);   /* refused while there is room */
    lumilang_values_debug(&had);
    for (int key_index = 0; key_index < slots + 4; key_index++) {
        snprintf(keys[key_index], sizeof keys[key_index], "g.t.k%d", key_index);
        taken += lumilang_value_set_number(keys[key_index], key_index);
    }
    int count;
    lumilang_values_debug(&count);
    bool long_key = lumilang_value_set_number("g.this.is.too.long", 1);
    snprintf(got, sizeof got, "%d taken, %d keys, a 18-byte key %s", taken, count, long_key ? "taken" : "refused");
    expect("past LUMILANG_GLOBAL_MAX keys or 15 bytes a set is refused, not dropped silently",
           count == slots && taken == slots - had && !long_key && !quoted);
}

/* An ignored set's cost on this host, for the PR: one slot search and a compare. */
static void an_ignored_set_is_cheap(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_load(DOC, "{\"plain\":\"p\"}", &rep);
    int before = patches();
    for (int set = 0; set < 100000; set++) {
        lumilang_value_set_number("g.time.hour", 7);
        lumilang_values_apply();
    }
    snprintf(got, sizeof got, "patches +%d", patches() - before);
    expect("a hundred thousand unchanged sets make at most one patch", patches() - before <= 1);
}

RUN_ALL(a_declared_global_reads_its_default_until_the_host_feeds_it, a_moved_global_patches_in_place_once,
        a_moved_global_reads_again_only_its_readers,
        a_moved_global_restates_the_looks_that_read_it, a_feed_while_another_screen_shows_patches_nothing,
        a_set_nothing_reads_costs_nothing, the_host_hears_the_wanted_set_before_the_build_reads_it,
        a_structural_flip_is_one_patch_pass, a_component_reads_the_global_unscoped,
        a_document_cannot_write_a_global, the_registry_is_bounded_and_says_so, an_ignored_set_is_cheap)
