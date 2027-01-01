/* What a document that arrived, or a script, can do to the host's own screens: write into one, lie over one, or carry
 * what it typed or scrolled into one. The records build, the panel's packed screens and a double for the python
 * capability that hands the test the calls a script has.
 * @req SEC-32 */
#include <stdio.h>
#include <string.h>

#include "lumilang_input.h"
#include "lumilang_records_rig.h"
#include "../../plugin/host/fakes/fake_cap_python.c"   /* the capability's double: s_host holds a script's calls */

#define TAG builtin_doc_tag   /* each panel file names its own TAG */
#include "../main/builtin_doc.c"
#undef TAG
#include "lumibundle.h"

static const char *const LAYER_NAMES[] = {"sys_settings", "sys_nav", "sys_overlay", "sys_gesture", "sys_console", "sys_fps"};

static char s_heard[48], s_text[48], got[200];
static bool s_heard_local;

static void heard(const lumilang_event_t *event)
{
    snprintf(s_heard, sizeof s_heard, "%s", event->verb ? event->verb : "");
    snprintf(s_text, sizeof s_text, "%s", event->kind == LUMILANG_EVENT_TEXT ? event->text : "");
    s_heard_local = event->local;
}

static void quiet(void) { s_heard[0] = s_text[0] = '\0'; }

#define DOCUMENT(children) \
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[" children "]}}"
#define LABEL(id, text) "{\"type\":\"label\",\"id\":\"" id "\",\"text\":\"" text "\"}"
#define WRITER \
    "{\"type\":\"button\",\"id\":\"write\",\"width\":200,\"height\":60,\"text\":\"w\"," \
    "\"on\":{\"tap\":{\"set\":{\"title\":\"app\",\"bar\":9999,\"pill\":0,\"hint\":1}}}}"
#define FIELD(id, verb) "{\"type\":\"input\",\"id\":\"" id "\",\"width\":200,\"on\":{\"submit\":\"" verb "\"}}"

static const char APP[] = DOCUMENT(LABEL("own", "{title}") "," WRITER);

static void settle(void) { rig_run(rig_now() + 40); }

static void tap_record(const char *id)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) {
        broke("no record '%s' is shown to tap", id);
        return;
    }
    rig_tap((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2);
    settle();
}

static void type_key(const char *name)
{
    int32_t x, y;
    if (!rig_key(name, &x, &y)) {
        broke("no key '%s' is up", name);
        return;
    }
    rig_tap(x, y);
    settle();
}

/* A layer's row alone: rig_record() answers with the screen's first. */
static bool layer_record(const char *id, lumilang_dump_record_t *row)
{
    for (int index = 0; lumilang_dump_row(true, index, row); index++)
        if (row->id && !strcmp(row->id, id) && !row->hidden) return true;
    return false;
}

static int32_t height_of(const char *id)
{
    lumilang_dump_record_t row;
    return layer_record(id, &row) ? row.area.y2 - row.area.y1 + 1 : 0;
}

/* The glass as at boot: no layer up, no keyboard, no document. */
static void fresh(void)
{
    for (unsigned layer = 0; layer < sizeof LAYER_NAMES / sizeof LAYER_NAMES[0]; layer++) lumilang_layer_close(LAYER_NAMES[layer]);
    lumilang_keyboard_back();
    rig_screen_replace();
    settle();
    quiet();
}

static const char *layer_text(const char *id)
{
    lumilang_dump_record_t row;
    return layer_record(id, &row) && row.text ? row.text : "(none)";
}

static void a_layer_reads_none_of_the_screens_local_keys(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(APP, "{\"title\":\"screen\"}", &report);
    tap_record("write");
    lumilang_overlay_load("over", DOCUMENT(LABEL("said", "{title}")), "{\"title\":\"panel\"}", &report);
    settle();
    snprintf(got, sizeof got, "screen '%s', layer '%s'", rig_text("own"), layer_text("said"));
    expect("a layer shows its own state, the screen its tap's write", !strcmp(rig_text("own"), "app") && !strcmp(layer_text("said"), "panel"));

    lumilang_overlay_patch("{\"title\":\"newer\"}");
    bool wrote = s_host->set("title", "\"script\"");
    s_host->redraw();
    settle();
    snprintf(got, sizeof got, "set %d, screen '%s', layer '%s'", wrote, rig_text("own"), layer_text("said"));
    expect("a script's write reaches its screen and no layer", wrote && !strcmp(rig_text("own"), "script") && !strcmp(layer_text("said"), "newer"));
}

static void the_settings_sheet_and_the_pill_keep_their_own_state(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(APP, NULL, &report);
    tap_record("write");
    lumilang_layer_load("sys_settings", builtin_document("sys_settings"), "{\"bar\":0,\"pill\":0,\"navigation\":\"gesture\"}", &report);
    settle();
    snprintf(got, sizeof got, "set_sheet %d px high, set_home %d", (int) height_of("set_sheet"), (int) height_of("set_home"));
    expect("an app's `bar` leaves the settings sheet its rows and Home", height_of("set_sheet") > 100 && height_of("set_home") > 20);
    lumilang_layer_close("sys_settings");

    lumilang_layer_load("sys_nav", builtin_document("sys_nav"), "{\"bar\":0,\"pill\":1,\"hint\":0}", &report);
    settle();
    snprintf(got, sizeof got, "pill %d px, hint %d px", (int) height_of("nav_edge"), (int) height_of("sys_hold_hint"));
    expect("an app's `pill` and `hint` leave the navigation layer as the panel set it", height_of("nav_edge") && !height_of("sys_hold_hint"));
}

static void a_script_writes_nothing_into_the_hosts_own_screen(void)
{
    lumilang_report_t report;
    fresh();
    lumilang_load_local(APP, "{\"title\":\"panel\"}", &report);
    settle();
    bool wrote = s_host->set("title", "\"script\"");
    s_host->redraw();
    settle();
    snprintf(got, sizeof got, "set %d, shows '%s'", wrote, rig_text("own"));
    expect("a script's write is refused while the host's screen is up", !wrote && !strcmp(rig_text("own"), "panel"));

    quiet();
    s_host->emit("sys.restart", NULL);
    settle();   /* a report is delivered after the call that raised it */
    snprintf(got, sizeof got, "'%s', local %d", s_heard, s_heard_local);
    expect("a script's emit is never reported as the host's own", !strcmp(s_heard, "sys.restart") && !s_heard_local);
}

static void a_copy_of_the_hosts_screen_hands_it_no_local_keys(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(APP, "{\"title\":\"screen\"}", &report);
    tap_record("write");
    lumilang_load_local(APP, "{\"title\":\"panel\"}", &report);
    settle();
    snprintf(got, sizeof got, "shows '%s'", rig_text("own"));
    expect("the host's screen of the same text starts without the document's writes", !strcmp(rig_text("own"), "panel"));
}

static void a_layer_closes_the_screens_keyboard(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(DOCUMENT(FIELD("pw", "app.pw")), NULL, &report);
    tap_record("pw");
    bool opened = lumilang_keyboard_open();
    lumilang_overlay_load("over", DOCUMENT(LABEL("said", "system")), NULL, &report);
    settle();
    snprintf(got, sizeof got, "opened %d, still up %d", opened, lumilang_keyboard_open());
    expect("an arrived document's keyboard goes as the host's layer comes", opened && !lumilang_keyboard_open());
}

static void a_layer_leaves_the_hosts_own_keyboard(void)
{
    lumilang_report_t report;
    fresh();
    lumilang_load_local(DOCUMENT(FIELD("pw", "sys.pw")), NULL, &report);
    settle();
    tap_record("pw");
    type_key("a");
    lumilang_overlay_load("over", DOCUMENT(LABEL("said", "system")), NULL, &report);
    settle();
    snprintf(got, sizeof got, "keyboard %d", lumilang_keyboard_open());
    expect("a layer leaves the keyboard of the host's own screen and what was typed", lumilang_keyboard_open());
}

/* Typed text, `from` into a field of `id`, then the other side's document with a field of the same id. */
static void typed_across(const char *what, bool from_host)
{
    static const char FIRST[] = DOCUMENT(FIELD("secret", "one.said"));
    static const char SECOND[] = DOCUMENT(LABEL("said", "other") "," FIELD("secret", "two.said"));
    lumilang_report_t report;
    fresh();
    (from_host ? lumilang_load_local : lumilang_load)(FIRST, NULL, &report);
    settle();
    tap_record("secret");
    type_key("a");
    (from_host ? lumilang_load : lumilang_load_local)(SECOND, NULL, &report);
    settle();
    lumilang_dump_record_t row;
    bool shown = rig_record("secret", &row);
    snprintf(got, sizeof got, "keyboard %d, field '%s'", lumilang_keyboard_open(), shown && row.text ? row.text : "");
    expect(what, !lumilang_keyboard_open() && shown && !(row.text && strchr(row.text, 'a')));
}

static void typed_text_stays_on_its_own_side(void)
{
    typed_across("what was typed into the host's screen never reaches a document that replaces it", true);
    typed_across("what a document typed never reaches the host's screen that replaces it", false);
}

static void a_layers_keyboard_is_not_taken_by_the_screen(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(DOCUMENT(LABEL("own", "app")), NULL, &report);
    lumilang_overlay_load("over", DOCUMENT(FIELD("look", "sys.look")), NULL, &report);
    settle();
    tap_record("look");
    type_key("a");
    rig_load(DOCUMENT(LABEL("own", "next") "," FIELD("look", "app.look")), NULL, &report);
    settle();
    quiet();
    type_key("b");
    type_key("enter");
    snprintf(got, sizeof got, "'%s' with '%s'", s_heard, s_text);
    expect("a layer's field keeps its keyboard when the screen builds a field of the same id",
           !strcmp(s_heard, "sys.look") && !strcmp(s_text, "ab"));
}

static const char UNDER[] =
    "{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"under\",\"width\":\"fill\",\"height\":\"fill\",\"text\":\"app\","
    "\"on\":{\"tap\":\"app.tap\"}}}";

static void nothing_under_a_covering_layer_hears_a_press(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(UNDER, NULL, &report);
    lumilang_overlay_load("over", "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
                               "\"style\":{\"background-color\":\"#000000\"},\"children\":[" LABEL("said", "system") "]}}",
                       NULL, &report);
    settle();
    quiet();
    rig_tap(240, 160);
    settle();
    snprintf(got, sizeof got, "'%s'", s_heard);
    expect("a press a covering layer's records do not take reaches nothing under it", !s_heard[0]);

    fresh();
    rig_load(UNDER, NULL, &report);
    lumilang_layer_load("sys_settings", builtin_document("sys_settings"), "{\"bar\":0,\"pill\":1,\"navigation\":\"edge\"}", &report);
    settle();
    quiet();
    rig_tap(12, 315);   /* the strip the sheet leaves free for the edge pill */
    settle();
    snprintf(got, sizeof got, "'%s'", s_heard);
    expect("a press in the settings sheet's free strip reaches no app", !s_heard[0]);
}

#define SCROLLED_ROW LABEL("row", "a row that takes its line")
#define SCROLLED_FOUR SCROLLED_ROW "," SCROLLED_ROW "," SCROLLED_ROW "," SCROLLED_ROW
static const char LIST[] =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"id\":\"list\",\"width\":\"fill\",\"height\":\"fill\",\"scroll\":\"y\",\"children\":["
    LABEL("first", "first") "," SCROLLED_FOUR "," SCROLLED_FOUR "," SCROLLED_FOUR "," SCROLLED_FOUR "]}}";

static void a_documents_scroll_is_not_the_hosts(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t before = {0}, scrolled = {0}, after = {0};
    fresh();
    lumilang_load_local(LIST, NULL, &report);
    settle();
    bool had = rig_record("first", &before);
    fresh();
    rig_load(LIST, NULL, &report);
    settle();
    for (int step = 0; step <= 8; step++) rig_finger(240, 250 - 20 * step, true, rig_now() + 20);
    rig_finger(240, 90, false, rig_now() + 20);
    rig_run(rig_now() + 600);
    bool moved = rig_record("first", &scrolled) && scrolled.area.y1 < before.area.y1;
    lumilang_load_local(LIST, NULL, &report);
    settle();
    bool has = rig_record("first", &after);
    snprintf(got, sizeof got, "first row at %d, a document's at %d, then %d", (int) before.area.y1, (int) scrolled.area.y1,
             (int) after.area.y1);
    expect("the host's screen opens at its top whatever a document had scrolled to", had && moved && has && after.area.y1 == before.area.y1);
}

/* One text up as the screen and as a layer, so their sweeps share their handles. */
#define EASED \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"box\",\"id\":\"px\",\"width\":10,\"height\":10,\"at\":[{\"$\":\"x\",\"ease\":{\"duration\":200}},50]}]}}"

static void a_screens_sweep_reads_nothing_into_a_layer(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t before, after;
    fresh();
    rig_load(EASED, "{\"x\":50}", &report);
    lumilang_overlay_load("over", EASED, "{\"x\":50}", &report);
    settle();
    bool had = layer_record("px", &before);
    lumilang_patch("{\"x\":90}", &report);
    rig_run(rig_now() + 400);
    bool has = layer_record("px", &after);
    snprintf(got, sizeof got, "the layer's box at %d, then %d", had ? (int) before.area.x1 : -999, has ? (int) after.area.x1 : -999);
    expect("a sweep of the screen's value moves nothing in a layer", had && has && after.area.x1 == before.area.x1);
}

/* The layer's bar lies on the screen's, so the pixels there are the layer's. */
#define EASED_BAR \
    DOCUMENT("{\"type\":\"bar\",\"id\":\"level\",\"width\":200,\"height\":20," \
             "\"value\":{\"$\":\"level\",\"min\":0,\"max\":100,\"ease\":{\"duration\":200}}}")

static void a_screens_sweep_feeds_no_layers_reading(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(EASED_BAR, "{\"level\":20}", &report);
    lumilang_overlay_load("over", EASED_BAR, "{\"level\":20}", &report);
    settle();
    int before = (int) rig_bar("level", 0, 100);
    lumilang_patch("{\"level\":80}", &report);
    rig_run(rig_now() + 400);
    int after = (int) rig_bar("level", 0, 100);
    snprintf(got, sizeof got, "the layer's bar read %d, then %d", before, after);
    expect("a sweep of the screen's value fills no bar of a layer", before == 20 && after == 20);
}

static void a_layers_patch_moves_by_its_own_state(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t under = {0}, over = {0};
    fresh();
    rig_load(EASED, "{\"x\":50}", &report);
    lumilang_overlay_load("over", EASED, "{\"x\":50}", &report);
    settle();
    lumilang_patch("{\"x\":90}", &report);
    rig_run(rig_now() + 400);
    lumilang_overlay_patch("{\"x\":60}");
    rig_run(rig_now() + 400);
    bool had = rig_record("px", &under) && layer_record("px", &over);
    snprintf(got, sizeof got, "the layer's box at %d, the screen's at %d", (int) over.area.x1, (int) under.area.x1);
    expect("a layer's patch shows its own value and leaves the screen's sweep alone", had && over.area.x1 == 115 && under.area.x1 == 175);
}

static void a_layers_finger_writes_no_key(void)
{
    lumilang_report_t report;
    fresh();
    rig_load(DOCUMENT(LABEL("own", "{lvl}")), "{\"lvl\":1}", &report);
    lumilang_overlay_load("over", DOCUMENT("{\"type\":\"slider\",\"id\":\"s\",\"width\":300,\"height\":40,"
                                        "\"bind\":{\"$\":\"lvl\",\"min\":0,\"max\":100}}"), NULL, &report);
    settle();
    tap_record("s");
    snprintf(got, sizeof got, "ignored %d, the screen's key reads '%s'", (int) report.ignored_props, rig_text("own"));
    expect("a layer's bound slider writes no key, and the load says it was ignored", report.ignored_props && !strcmp(rig_text("own"), "1"));
}

int main(void)
{
    printf("SEC-32: what a document or a script can do to the host's own screens\n\n");
    world();
    lumilang_layers_name(LAYER_NAMES, sizeof LAYER_NAMES / sizeof LAYER_NAMES[0]);
    lumilang_python_up();
    lumilang_on_event(heard);
    a_layer_reads_none_of_the_screens_local_keys();
    the_settings_sheet_and_the_pill_keep_their_own_state();
    a_script_writes_nothing_into_the_hosts_own_screen();
    a_copy_of_the_hosts_screen_hands_it_no_local_keys();
    a_layer_closes_the_screens_keyboard();
    a_layer_leaves_the_hosts_own_keyboard();
    typed_text_stays_on_its_own_side();
    a_layers_keyboard_is_not_taken_by_the_screen();
    nothing_under_a_covering_layer_hears_a_press();
    a_documents_scroll_is_not_the_hosts();
    a_screens_sweep_reads_nothing_into_a_layer();
    a_screens_sweep_feeds_no_layers_reading();
    a_layers_patch_moves_by_its_own_state();
    a_layers_finger_writes_no_key();
    printf("\nSEC-32: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
