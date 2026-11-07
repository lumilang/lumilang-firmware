/*
 * Global state (UI-89): a document reads the host keys it declares in `globals`, a moved one is
 * patched in place, and a set nothing reads costs no patch, rebuild or redraw.
 * @req UI-89
 *
 *     python3 panel/test/test_lumilang_global.py
 */
#include <stdlib.h>

#include "lumilang_test_util.h"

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

int32_t lumilang_trig_debug(bool *building);   // namecheck: ok lumilang.c's own symbol, the first running look's start tick (-1 with none)

static char got[256];
static int wants;
static void on_want(void) { wants++; lumilang_value_set_number("g.time.valid", 1); }

static const char *text(const char *id)
{
    lv_obj_t *o = by_id(lv_screen_active(), id);
    return o ? lv_label_get_text(o) : "(none)";
}

static int patches(void)
{
    int n;
    return lumilang_values_debug(&n);
}

static void reset(void)
{
    world();
    lvmock_defer_async(true);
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
    int before = patches();
    render_t was = { .screen_before = lvmock_serial(lv_screen_active()) };
    lvmock_trace_reset();
    lumilang_value_set_number("g.time.hour", 7);
    int r = lumilang_values_apply();
    was.created = lvmock_created();
    was.screen_after = lvmock_serial(lv_screen_active());
    char laid_out[24];
    snprintf(laid_out, sizeof laid_out, "layout #%d", was.screen_after);
    snprintf(got, sizeof got, "apply %d, hour \"%s\", built %d, screen #%d -> #%d, patches +%d", r, text("h"),
             was.created, was.screen_before, was.screen_after, patches() - before);
    expect("a moved global is patched into the widget bound to it, with no widget built",
           r == 1 && !strcmp(text("h"), "7") && !rebuilt(&was) && patches() == before + 1);
    expect("and the screen is laid out at once, so a dump straight after describes it", lvmock_find(laid_out, 0) >= 0);
}

static void a_moved_global_restates_the_looks_that_read_it(void)
{
    lumilang_report_t report;
    bool building;
    reset();
    lumilang_load(LOOK, NULL, &report);
    int32_t idle = lumilang_trig_debug(&building);
    lumilang_value_set_number("g.time.hour", 20);
    int applied = lumilang_values_apply();
    int32_t started = lumilang_trig_debug(&building);
    snprintf(got, sizeof got, "apply %d, look start %d before and %d after", applied, (int) idle, (int) started);
    expect("a patched global starts the look whose condition it makes true", applied == 1 && idle == -1 && started >= 0);
}

static void a_feed_while_another_screen_shows_patches_nothing(void)
{
    lumilang_report_t report;
    reset();
    lumilang_load(DOC, "{\"plain\":\"p\"}", &report);
    lv_screen_load(lv_obj_create(NULL));
    int before = patches();
    lumilang_value_set_number("g.time.hour", 7);
    int applied = lumilang_values_apply();
    lvmock_run_async();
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
    int before = patches();
    lvmock_trace_reset();
    lvmock_inv_reset();
    lumilang_value_set_number("g.time.hour", 7);        /* unchanged */
    lumilang_value_set_number("g.time.second", 41);     /* not declared */
    int r = lumilang_values_apply();
    snprintf(got, sizeof got, "apply %d, patches +%d, built %d, invalidated %d area(s) %d whole",
             r, patches() - before, lvmock_created(), lvmock_inv_areas(), lvmock_inv_wholes());
    expect("an unchanged or undeclared global is no patch, no build and no redraw",
           r == 0 && patches() == before && lvmock_created() == 0 && !lvmock_inv_areas() && !lvmock_inv_wholes());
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

static void a_structural_flip_rebuilds_from_the_retained_document(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_value_set_number("g.time.hour", 10);
    lumilang_load(NIGHT, NULL, &rep);
    bool day = by_id(lv_screen_active(), "moon") == NULL || lv_obj_has_flag(by_id(lv_screen_active(), "moon"), LV_OBJ_FLAG_HIDDEN);
    lumilang_value_set_number("g.time.hour", 20);
    int r = lumilang_values_apply();
    lvmock_run_async();
    lv_obj_t *moon = by_id(lv_screen_active(), "moon");
    snprintf(got, sizeof got, "day hid it %d, apply %d, moon %p", day, r, (void *) moon);
    expect("a global that flips a `hidden` rebuilds, as a state key does",
           day && r == 2 && moon && !lv_obj_has_flag(moon, LV_OBJ_FLAG_HIDDEN));
}

static void a_component_reads_the_global_unscoped(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_value_set_number("g.time.hour", 9);
    lumilang_load(COMP, NULL, &rep);
    snprintf(got, sizeof got, "text \"%s\"", lvmock_all_text(lv_screen_active()));
    expect("inside a component a declared global is the host's, not `c1.g.time.hour`",
           strstr(lvmock_all_text(lv_screen_active()), "9") != NULL);
}

static void a_document_cannot_write_a_global(void)
{
    lumilang_report_t rep;
    reset();
    lumilang_value_set_number("g.time.hour", 5);
    lumilang_load(SETTER, NULL, &rep);
    lvmock_fire(by_id(lv_screen_active(), "b"), LV_EVENT_CLICKED);
    lvmock_run_async();
    snprintf(got, sizeof got, "hour \"%s\"", text("h"));
    expect("a `set` naming a global is dropped: the host's value stays", !strcmp(text("h"), "5"));
}

static void the_registry_is_bounded_and_says_so(void)
{
    enum { slots = 16 };   /* LUMILANG_GLOBAL_MAX, which stays inside lumilang.c */
    reset();
    char key[32];
    int taken = 0, had;
    bool quoted = lumilang_value_set_number("g.\"q", 1);   /* refused while there is room */
    lumilang_values_debug(&had);
    for (int key_index = 0; key_index < slots + 4; key_index++) {
        snprintf(key, sizeof key, "g.t.k%d", key_index);
        taken += lumilang_value_set_number(key, key_index);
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
    for (int i = 0; i < 100000; i++) {
        lumilang_value_set_number("g.time.hour", 7);
        lumilang_values_apply();
    }
    snprintf(got, sizeof got, "patches +%d", patches() - before);
    expect("a hundred thousand unchanged sets make at most one patch", patches() - before <= 1);
}

RUN_ALL(a_declared_global_reads_its_default_until_the_host_feeds_it, a_moved_global_patches_in_place_once,
        a_moved_global_restates_the_looks_that_read_it, a_feed_while_another_screen_shows_patches_nothing,
        a_set_nothing_reads_costs_nothing, the_host_hears_the_wanted_set_before_the_build_reads_it,
        a_structural_flip_rebuilds_from_the_retained_document, a_component_reads_the_global_unscoped,
        a_document_cannot_write_a_global, the_registry_is_bounded_and_says_so, an_ignored_set_is_cheap)
