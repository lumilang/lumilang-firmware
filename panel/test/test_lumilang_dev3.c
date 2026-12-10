/*
 * DEV-3, kept true on the records build: "updating a subject redraws only what is bound to it".
 * @req DEV-3
 *
 *     python3 panel/test/test_lumilang_dev3.py
 *
 * Both directions, because one alone is worthless: a renderer that patches nothing passes "did not rebuild" and
 * shows a stale screen. So each case asks whether a screen was built (lumilang_builds_debug(), and the screen's own
 * identity) and what the glass reads afterwards (the dump's rows). No instruction count, timer or budget here.
 */
#include <stdlib.h>

#include "lumilang_assets.h"
#include "lumilang_doc.h"
#include "lumilang_records_rig.h"
#include "luminode.h"
#include "plug_doc.h"
#include "lvglcmp/cmp_heap.c"   /* the heap counted: test_lumilang_dev3.py links the allocator with --wrap */

/* --------------------------------------------------------------- inputs --- */

/* A label's text, a bar's reading, a button's disabled state, and one `hidden` a state can flip. */
static const char *DOC =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"label\", \"id\": \"txt\", \"text\": \"{time}\"},"
    "{\"type\":\"bar\",\"id\":\"bar\",\"width\":\"fill\",\"height\":8,"
      "\"hidden\":\"{shown == 0}\","
      "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}},"
    "{\"type\":\"button\",\"id\":\"btn\",\"text\":\"Go\","
      "\"disabled\":\"{busy == 1}\"}]}}";

/* DOC with one literal changed: the same shape, so only the text tells them apart. */
static const char *DOC_EDITED =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"label\", \"id\": \"txt\", \"text\": \"{time}\"},"
    "{\"type\":\"bar\",\"id\":\"bar\",\"width\":\"fill\",\"height\":8,"
      "\"hidden\":\"{shown == 0}\","
      "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}},"
    "{\"type\":\"button\",\"id\":\"btn\",\"text\":\"Stop\","
      "\"disabled\":\"{busy == 1}\"}]}}";

static const char *DOC_LIST =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"label\", \"id\": \"txt\", \"text\": \"{time}\"},"
    "{\"type\":\"col\",\"id\":\"list\",\"each\":{\"$\":\"rows\"},\"children\":["
      "{\"type\": \"label\", \"id\": \"row\", \"text\": \"{.name}\"}]}]}}";

#define S_A "{\"time\":\"10:20:30\",\"pct\":40,\"shown\":1,\"busy\":0}"
#define S_B "{\"time\":\"10:20:31\",\"pct\":41,\"shown\":1,\"busy\":1}"
#define S_HIDDEN "{\"time\":\"10:20:31\",\"pct\":41,\"shown\":0,\"busy\":1}"

/* Two classes that differ in shape, picked by a state: a stale pick leaves the wrong width up. @req UI-19 */
#define DOC_SCLASS \
    "{\"lumilang\":1," \
     "\"classes\":{\"wide_k\":{\"width\":80},\"narrow_k\":{\"width\":20}}," \
     "\"root\":{\"type\":\"col\",\"children\":[" \
     "{\"type\":\"box\",\"id\":\"k\"," \
       "\"class\":\"{big == 1 ? 'wide_k' : 'narrow_k'}\"}]}}"
#define S_BIG    "{\"big\":1}"
#define S_SMALL  "{\"big\":0}"

/* DOC's three nodes in a box of its own size, the bar holding a bound label. @req UI-15 */
#define DOC_GATE \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\": \"label\", \"id\": \"txt\", \"text\": \"{time}\"}," \
    "{\"type\":\"box\",\"id\":\"bar\",\"width\":40,\"height\":20,\"hidden\":\"{shown == 0}\"," \
      "\"children\":[{\"type\": \"label\", \"id\": \"pct\", \"text\": \"{pct}\"}]}," \
    "{\"type\": \"button\", \"id\": \"btn\", \"text\": \"Go\", \"disabled\": \"{busy == 1}\"}]}}"
#define S_SHOWN_42 "{\"time\":\"10:20:32\",\"pct\":42,\"shown\":1,\"busy\":1}"

#define L_TWO   "{\"time\":\"t\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"}]}"
#define L_THREE "{\"time\":\"t\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"},{\"name\":\"c\"}]}"
#define L_TWO_LATER "{\"time\":\"u\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"}]}"

static const char *DOC_LIST_READS_STATE =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"label\", \"id\": \"txt\", \"text\": \"{time}\"},"
    "{\"type\":\"col\",\"id\":\"list\",\"each\":{\"$\":\"rows\"},\"children\":["
      "{\"type\": \"label\", \"id\": \"row\", \"text\": \"{time}\"}]}]}}";

/* `height` is the one geometry property SPEC section 6 lets a binding reach. */
static const char *DOC_HEIGHT =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\": \"box\", \"id\": \"slat\", \"width\": 40, \"height\": \"{h}\"}]}}";
static const char *DOC_HEIGHT_MIN =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,\"height\":{\"$\":\"h\",\"min\":20}}]}}";
static const char *DOC_HEIGHT_EXPR_MIN =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,\"height\":{\"expr\":\"h\",\"min\":20}}]}}";
#define S_H_A "{\"h\":40}"
#define S_H_B "{\"h\":90}"

/* ------------------------------------------------------ the observation --- */

typedef struct {
    int built;                        /* screens built by this render */
    const void *screen_before, *screen_after;
} render_t;

static render_t render(const char *doc, const char *state, lumilang_report_t *report)
{
    render_t r = { lumilang_builds_debug(), rig_screen(), NULL };
    rig_load(doc, state, report);
    r.built = lumilang_builds_debug() - r.built;
    r.screen_after = rig_screen();
    return r;
}

static render_t patch_state(const char *state, lumilang_report_t *report, esp_err_t *status)
{
    render_t r = { lumilang_builds_debug(), rig_screen(), NULL };
    *status = lumilang_patch(state, report);
    rig_run(rig_now() + 5);
    r.built = lumilang_builds_debug() - r.built;
    r.screen_after = rig_screen();
    return r;
}

static bool rebuilt(const render_t *r) { return r->built > 0 || r->screen_after != r->screen_before; }

/* The row the document calls `id`, hidden ones too; false: none. */
static bool row_named(const char *id, lumilang_dump_record_t *row)
{
    for (int index = 0; rig_row(index, row); index++)
        if (row->id && !strcmp(row->id, id)) return true;
    return false;
}

static bool shown(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row);
}

static bool disabled(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) && !row.enabled;
}

static int32_t height_of(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) ? row.area.y2 - row.area.y1 + 1 : -1;
}

/* =========================================== a look on an arc's strokes === */
/* An arc at `value` in `classes` ("ring": a 12 px stroke, no knob; "lit": both strokes in other colours) and `look`. */
static const char ARC_DOCUMENT[] =
    "{\"lumilang\":1,\"id\":\"ring\",\"classes\":{\"ring\":{\"arc-width\":12,\"arc-knob\":false},"
    "\"lit\":{\"arc-color\":\"danger\",\"track-color\":\"accent-container\"}},\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"arc\",\"id\":\"dial\",\"width\":100,\"height\":100,\"value\":%s,\"class\":%s%s}]}}";

/* The dial's drawn middle row from its left edge to its centre, folded to one number. */
static uint32_t ring_ink(void)
{
    lumilang_dump_record_t row;
    if (!rig_record("dial", &row)) return 0;
    int32_t middle = (row.area.y1 + row.area.y2) / 2;
    uint32_t ink = 0;
    for (int32_t x = row.area.x1; x <= (row.area.x1 + row.area.x2) / 2; x++) ink = ink * 31u + rig_pixel(x, middle);
    return ink;
}

static uint32_t arc_drawn(const char *value, const char *classes, const char *look)
{
    char doc[sizeof ARC_DOCUMENT + 160];
    lumilang_report_t report;
    snprintf(doc, sizeof doc, ARC_DOCUMENT, value, classes, look);
    rig_load(doc, "{\"lit\":0}", &report);
    rig_run(rig_now() + 600);
    return ring_ink();
}

/* @req UI-66 - a look that holds sets an arc's lit or unlit stroke as a class does, and lets it go when it stops. */
static void a_look_sets_an_arcs_strokes(void)
{
    static const struct { const char *name, *value, *look; } CASES[] = {
        { "a look that holds sets an arc's arc-color as a class does, and lets it go", "100",
          ",\"while\":[{\"state\":\"{lit == 1}\",\"duration\":0,\"arc-color\":\"danger\"}]" },
        { "a look that holds sets an arc's track-color as a class does, and lets it go", "0",
          ",\"while\":[{\"state\":\"{lit == 1}\",\"duration\":0,\"track-color\":\"accent-container\"}]" },
    };
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        lumilang_report_t report;
        esp_err_t status;
        world();
        uint32_t twin = arc_drawn(CASES[index].value, "[\"ring\",\"lit\"]", "");
        uint32_t bare = arc_drawn(CASES[index].value, "\"ring\"", "");
        uint32_t before = arc_drawn(CASES[index].value, "\"ring\"", CASES[index].look);
        patch_state("{\"lit\":1}", &report, &status);
        rig_run(rig_now() + 600);
        uint32_t holds = ring_ink();
        patch_state("{\"lit\":0}", &report, &status);
        rig_run(rig_now() + 600);
        uint32_t after = ring_ink();
        start(CASES[index].name);
        if (twin == bare) broke("the class drew the bare arc's row, so the row reads nothing");
        else if (holds != twin || before != bare || after != bare)
            broke("the row is %s before, %s while the look holds, %s after; want the bare arc's, the class's, the bare arc's.",
                  before == bare ? "bare" : "other", holds == twin ? "the class's" : holds == bare ? "bare" : "other",
                  after == bare ? "bare" : after == twin ? "the class's" : "other");
        else passed();
    }
}

/* ================================================== the fast path holds === */

static void a_state_only_change_does_not_rebuild_the_tree(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC, S_A, &rep);
    int nodes = rep.nodes;
    render_t r = render(DOC, S_B, &rep);
    start("a state-only change does not rebuild the tree");
    if (rebuilt(&r)) broke("a state-only change built %d screen(s). DEV-3 requires that updating a subject redraws only what is bound to it.", r.built);
    else passed();
    start("and answers with the report of the screen that is up");
    if (rep.nodes != nodes) broke("the report says %d node(s) where the screen up has %d.", rep.nodes, nodes);
    else passed();
}

static void a_state_only_change_updates_the_widgets_bound_to_it(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC, S_A, &rep);
    int32_t bar_at_a = rig_bar("bar", 0, 100);
    rig_load(DOC, S_B, &rep);
    start("a state-only change updates the widgets bound to it");
    const char *txt = rig_text("txt");
    int32_t bar = rig_bar("bar", 0, 100);
    bool off = disabled("btn");
    if (strcmp(txt, "10:20:31") || bar != 41 || !off)
        broke("the glass is stale: text \"%s\" (want \"10:20:31\"), bar %d (want 41), disabled %s (want true).", txt, (int) bar, off ? "true" : "false");
    else passed();
    rig_load(DOC, S_A, &rep);
    start("and moves them back when the state moves back");
    if (disabled("btn") || rig_bar("bar", 0, 100) != bar_at_a) broke("the state went back and the glass did not: bar %d (first drawn %d), disabled %d.", (int) rig_bar("bar", 0, 100), (int) bar_at_a, disabled("btn"));
    else passed();
}

/* @req UI-56 - `checked` is a value, patched like `disabled`, never a rebuild. */
static void a_checked_flip_patches_without_rebuilding(void)
{
    static const char *DOC_CHECKED =
        "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\": \"row\", \"id\": \"lamp\", \"checked\": \"{on == 1}\", \"on\": {\"tap\": \"lamp.set\"}}]}}";
    lumilang_report_t rep;
    lumilang_dump_record_t lamp = { 0 };
    world();
    rig_load(DOC_CHECKED, "{\"on\":0}", &rep);
    render_t r = render(DOC_CHECKED, "{\"on\":1}", &rep);
    bool on = rig_record("lamp", &lamp) && lamp.checked;
    start("a checked flip patches the node without a rebuild");
    if (rebuilt(&r) || !on) broke("checked 0 -> 1: rebuilt %s, checked %s", rebuilt(&r) ? "yes" : "no", on ? "on" : "off");
    else passed();
    r = render(DOC_CHECKED, "{\"on\":0}", &rep);
    on = rig_record("lamp", &lamp) && lamp.checked;
    start("and back");
    if (rebuilt(&r) || on) broke("checked 1 -> 0 rebuilt or left checked on");
    else passed();
}

/* ======================================= a change of shape, on records === */
/* A state that flips a `hidden` or picks another class is one patch pass on records, as SPEC 'Global state' says a
 * state change is; the glass must then show the tree the document and state describe. */

static void a_conditional_flip_is_patched_in_place(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC, S_A, &rep);
    int nodes = rep.nodes;
    render_t r = render(DOC, S_HIDDEN, &rep);
    start("a conditional flip is patched in place, nothing built");
    if (rebuilt(&r)) broke("a `hidden` flip built %d screen(s); a state change is patched, nothing built.", r.built);
    else if (shown("bar")) broke("the bar's `hidden` resolves true and the bar is still shown.");
    else if (rep.nodes != nodes) broke("the report says %d node(s); the screen up has %d.", rep.nodes, nodes);
    else passed();
}

/* @req UI-19 @req DEV-3 */
static void a_conditional_style_class_is_patched_in_place(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_SCLASS, S_BIG, &rep);
    int32_t wide = rig_width("k");
    render_t r = render(DOC_SCLASS, S_SMALL, &rep);
    int32_t narrow = rig_width("k");
    start("a conditional style class is patched in place, nothing built");
    if (wide != 80) broke("the setup is wrong: the node should be 80 px wide under `wide_k` and it is %d.", (int) wide);
    else if (rebuilt(&r)) broke("a class pick built %d screen(s); a state change is one patch pass.", r.built);
    else if (narrow != 20) broke("after the pick the node is %d px wide; `narrow_k` says 20.", (int) narrow);
    else passed();
}

static void an_each_changing_length_patches_its_rows(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_LIST, L_TWO, &rep);
    render_t r = render(DOC_LIST, L_THREE, &rep);
    start("an `each` array changing length realises the list's rows again, without rebuilding the screen");
    if (rebuilt(&r)) broke("a list grew from two items to three and %d screen(s) were built.", r.built);
    else if (!strstr(rig_all_text(), "abc")) broke("a list grew from two items to three and the glass reads \"%s\".", rig_all_text());
    else passed();
}

static const char *DOC_BORDER_PICK =
    "{\"lumilang\":1,\"classes\":{\"tag\":{\"border-width\":1,\"background-color\":\"surface-2\"},"
    "\"alarm\":{\"border-width\":3,\"background-color\":\"warn\",\"font\":\"title\"},"
    "\"calm\":{\"background-color\":\"surface-1\",\"font\":\"title\"}},"
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"row\",\"id\":\"tag\",\"children\":[{\"type\":\"label\",\"text\":\"P1\"}],"
    "\"class\":[\"tag\", \"{level > 0 ? 'alarm' : 'calm'}\"]}]}}";

/* The border's third pixel in from the box's left edge, halfway down: the border's ink at 3 px, the ground at 1 px. */
static uint16_t third_pixel_in(void)
{
    lumilang_dump_record_t tag;
    return rig_record("tag", &tag) ? rig_pixel(tag.area.x1 + 2, (tag.area.y1 + tag.area.y2) / 2) : 0;
}

static void a_border_pick_patches_in_place(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t before = { 0 }, after = { 0 };
    world();
    rig_load(DOC_BORDER_PICK, "{\"level\":0}", &report);
    rig_record("tag", &before);
    uint16_t edge_before = rig_pixel(before.area.x1, (before.area.y1 + before.area.y2) / 2);
    render_t rendered = render(DOC_BORDER_PICK, "{\"level\":1}", &report);
    bool kept = rig_record("tag", &after) && after.record == before.record;
    uint16_t edge = rig_pixel(after.area.x1, (after.area.y1 + after.area.y2) / 2), third = third_pixel_in();
    start("a pick that moves a border its always-on class states, its font held, keeps the widget and takes the border");
    if (rebuilt(&rendered) || !kept) broke("%d screen(s) built, the box %s: a box key the node always has was rebuilt.", rendered.built, kept ? "kept" : "replaced");
    else if (third != edge) broke("the third pixel in is %04x, the edge %04x (before %04x): `alarm` says a 3 px border.", third, edge, edge_before);
    else passed();
}

static void a_value_beside_a_list_patches_without_rebuilding(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_LIST, L_TWO, &rep);
    render_t r = render(DOC_LIST, L_TWO_LATER, &rep);
    start("a value beside an `each` whose rows read only their item is patched, not rebuilt");
    if (rebuilt(&r)) broke("`time` moved beside a list whose rows read only `.name`, and %d screen(s) were built.", r.built);
    else if (strcmp(rig_text("txt"), "u")) broke("the patch left the label showing \"%s\", not \"u\".", rig_text("txt"));
    else passed();

    world();
    rig_load(DOC_LIST_READS_STATE, L_TWO, &rep);
    r = render(DOC_LIST_READS_STATE, L_TWO_LATER, &rep);
    start("and a list whose rows read a state key reads its new value");
    if (strcmp(rig_all_text(), "uuu")) broke("rows that read `time` read \"%s\" after a patch of `time` (want \"uuu\").", rig_all_text());
    else passed();
}

static void a_changed_document_falls_back_to_a_rebuild(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC, S_A, &rep);
    render_t r = render(DOC_EDITED, S_A, &rep);
    start("a changed document falls back to a rebuild");
    if (!rebuilt(&r)) broke("the document text changed and the renderer patched instead of building: a different document is a different screen.");
    else if (!strstr(rig_all_text(), "Stop")) broke("the document changed its button's label to \"Stop\" and the glass reads \"%s\".", rig_all_text());
    else passed();
}

static void assert_height_patches_without_rebuilding(const char *doc, int32_t want, const char *label)
{
    lumilang_report_t rep;
    world();
    rig_load(doc, S_H_A, &rep);
    render_t r = render(doc, S_H_B, &rep);
    start(label);
    if (rebuilt(&r)) broke("a bound `h` built %d screen(s).", r.built);
    else passed();
    start("and moves the box to the new height");
    if (height_of("slat") != want) broke("the box is %d px tall, want %d.", (int) height_of("slat"), (int) want);
    else passed();
}

static void assert_height_min_fallback_both_times(const char *doc, const char *build_label, const char *patch_label, const char *why)
{
    lumilang_report_t rep;
    world();
    rig_load(doc, "{}", &rep);
    int32_t built = height_of("slat");
    render_t r = render(doc, "{}", &rep);
    start(build_label);
    if (built != 20) broke("the box built at %d px, want 20 (the binding's own `min`).", (int) built);
    else passed();
    start(patch_label);
    if (rebuilt(&r) || height_of("slat") != 20) broke("re-rendering the identical state moved the box from 20 to %d px - %s.", (int) height_of("slat"), why);
    else passed();
}

static void bound_heights(void)
{
    assert_height_patches_without_rebuilding(DOC_HEIGHT, 90, "a bound height patches without rebuilding");
    assert_height_min_fallback_both_times(DOC_HEIGHT_MIN, "a bound height with no state value uses `min` at build",
        "and the same absent value does not move it on a patch", "build and patch disagreed about the fallback for an absent bound height");
    assert_height_patches_without_rebuilding(DOC_HEIGHT, 90, "an expr-arm bound height patches without rebuilding");
    assert_height_min_fallback_both_times(DOC_HEIGHT_EXPR_MIN, "an expr-arm bound height with no state value uses `min` at build",
        "and the same unresolved name does not move it on a patch", "build and patch disagreed about the fallback for an unresolved name in an expr-arm bound height");
}

/* ======================================== the document text is not kept === */

/* The caller's text, scribbled over and freed once lumilang_load() returns. */
static void render_and_drop(const char *doc, const char *state, lumilang_report_t *report)
{
    size_t size = strlen(doc) + 1;
    char *copy = malloc(size);
    memcpy(copy, doc, size);
    rig_load(copy, state, report);
    memset(copy, '#', size - 1);
    free(copy);
}

static void a_state_patch_needs_no_document_text(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC, S_A, &rep);
    int nodes = rep.nodes;
    render_t r = patch_state(S_B, &rep, &err);
    start("lumilang_patch() moves bound values with the document text freed");
    if (err != ESP_OK || rebuilt(&r) || rep.nodes != nodes)
        broke("a value-only state was refused (%s), built %d screen(s) or misreported it (%d nodes, want %d).", esp_err_to_name(err), r.built, rep.nodes, nodes);
    else if (strcmp(rig_text("txt"), "10:20:31") || rig_bar("bar", 0, 100) != 41 || !disabled("btn"))
        broke("the glass is stale after lumilang_patch(): text \"%s\".", rig_text("txt"));
    else passed();
}

static void a_structural_state_is_patched_from_the_parsed_tree(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC, S_A, &rep);
    int nodes = rep.nodes;
    render_t r = patch_state(S_HIDDEN, &rep, &err);
    start("a structural state is patched from the retained parsed tree, nothing built");
    if (strcmp(rig_text("txt"), "10:20:31")) broke("flipping `hidden` left the text \"%s\".", rig_text("txt"));
    else if (err != ESP_OK || rebuilt(&r) || shown("bar") || rep.nodes != nodes)
        broke("flipping `hidden` with no document text: %s, built %d, bar %s, %d nodes (want %d).", esp_err_to_name(err), r.built, shown("bar") ? "still up" : "gone", rep.nodes, nodes);
    else passed();
    patch_state(S_A, &rep, &err);
    start("and the bar comes back when the state moves back");
    if (err != ESP_OK || !shown("bar") || rep.nodes != nodes) broke("the bar did not come back (%s, %d nodes).", esp_err_to_name(err), rep.nodes);
    else passed();
}

#define DOC_ROUTE \
    "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"children\":[" \
    "{\"type\":\"line\",\"id\":\"ab\",\"route\":{\"from\":\"a.e\",\"to\":\"b.w\",\"shape\":\"straight\"}}," \
    "{\"type\":\"box\",\"id\":\"a\",\"width\":40,\"height\":20},{\"type\":\"box\",\"id\":\"b\",\"width\":40,\"height\":20}]}}"

/* @req UI-15 @req UI-37 */
static void a_gate_after_a_connector_screen_hides_in_place(void)
{
    lumilang_report_t report;
    esp_err_t status;
    lumilang_dump_record_t bar = { 0 }, after = { 0 };
    world();
    render_and_drop(DOC_ROUTE, "{}", &report);
    render_and_drop(DOC_GATE, S_A, &report);
    bool up = rig_record("bar", &bar);
    render_t patched = patch_state(S_HIDDEN, &report, &status);
    start("a gate on the screen that replaced a connector screen hides in place, as on a first screen");
    if (status != ESP_OK || rebuilt(&patched) || !up || !row_named("bar", &after) || after.record != bar.record || !after.hidden)
        broke("%s, %d built, bar %s.", esp_err_to_name(status), patched.built, up ? "kept" : "missing");
    else passed();
}

/* The serial the next parse takes: luminode numbers each parse, so two readings count the parses between them. */
static uint32_t next_parse(void)
{
    luminode_doc_t *probe = luminode_parse("{}", 2, NULL);
    uint32_t serial = probe ? probe->serial + 1 : 0;
    luminode_free(probe);
    return serial;
}

/* @req DEV-3 */
static void the_same_text_is_patched_without_parsing_it_again(void)
{
    lumilang_report_t rep;
    world();
    render_and_drop(DOC, S_A, &rep);
    uint32_t from = next_parse();
    render_t r = render(DOC, S_HIDDEN, &rep);
    uint32_t parses = next_parse() - 1 - from;
    start("the same text with a structural state is patched, the text not parsed again");
    if (rebuilt(&r) || shown("bar") || parses != 1)
        broke("built %d, bar %s, %u parses (want 1: the state, read once by the patch).", r.built, shown("bar") ? "up" : "gone", (unsigned) parses);
    else passed();
}

/* DOC_GATE's records as built: a flip in its box leaves them, and the screen, where they are. */
static struct { const void *screen; int txt, btn, bar, nodes, builds; lumilang_dump_record_t bar_row; } g_up;

/* The record's index in its tree, the screen's rows (hidden ones too) then the top layer's shown ones; -1 none. */
static int record_of(const char *id)
{
    lumilang_dump_record_t row;
    return row_named(id, &row) || rig_record(id, &row) ? row.record : -1;
}

static bool gate_kept(void)
{
    return rig_screen() == g_up.screen && record_of("txt") == g_up.txt && record_of("btn") == g_up.btn && lumilang_builds_debug() == g_up.builds;
}

/* @req UI-15 @req DEV-3 */
static void a_hidden_flip_hides_only_that_subtree(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    lumilang_dump_record_t bar = { 0 };
    world();
    render_and_drop(DOC_GATE, S_A, &rep);
    g_up.screen = rig_screen();
    g_up.txt = record_of("txt");
    g_up.btn = record_of("btn");
    g_up.bar = rig_record("bar", &bar) ? bar.record : -1;
    g_up.bar_row = bar;
    g_up.nodes = rep.nodes;
    g_up.builds = lumilang_builds_debug();

    render_t r = patch_state(S_HIDDEN, &rep, &err);
    start("a `hidden` that flips hides that subtree alone, kept; the screen and its other widgets stay");
    bool hid = err == ESP_OK && !rebuilt(&r) && gate_kept() && row_named("bar", &bar) && bar.record == g_up.bar && bar.hidden;
    if (!hid || rep.nodes != g_up.nodes) broke("%s, %d built, %d nodes (want %d).", esp_err_to_name(err), r.built, rep.nodes, g_up.nodes);
    else passed();
}

/* After a_hidden_flip_hides_only_that_subtree(), on the screen it left with the bar hidden. */
static void flipping_back_shows_the_same_subtree(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    lumilang_dump_record_t bar = { 0 };
    patch_state("{\"time\":\"10:20:31\",\"pct\":43,\"shown\":0,\"busy\":1}", &rep, &err);
    render_t r = patch_state("{\"time\":\"10:20:31\",\"pct\":43,\"shown\":1,\"busy\":1}", &rep, &err);
    bool up = rig_record("bar", &bar);
    start("flipping back shows the same subtree in its place, building nothing, with what moved while it was hidden");
    bool back = err == ESP_OK && !rebuilt(&r) && gate_kept() && up && bar.record == g_up.bar && !memcmp(&bar.area, &g_up.bar_row.area, sizeof bar.area)
             && !strcmp(rig_text("pct"), "43");
    if (!back || rep.nodes != g_up.nodes) broke("%s, %d built, bar %s, pct \"%s\", %d nodes (want %d).", esp_err_to_name(err), r.built,
                                                 up ? "up" : "not shown", rig_text("pct"), rep.nodes, g_up.nodes);
    else passed();
}

static void the_subtree_it_shows_is_patched_like_the_rest(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    render_t r = patch_state(S_SHOWN_42, &rep, &err);
    start("and the subtree it shows is patched like the rest");
    if (err != ESP_OK || rebuilt(&r) || strcmp(rig_text("pct"), "42") || record_of("bar") != g_up.bar) broke("%s, %d built, pct \"%s\".", esp_err_to_name(err), r.built, rig_text("pct"));
    else passed();
}

/* @req DEV-3 @req UI-15 */
#define DOC_KEY_TEXT \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\": \"label\", \"id\": \"txt\", \"text\": \"{time}\"}," \
    "{\"type\": \"button\", \"id\": \"pw\", \"text\": \"{pw}\"}," \
    "{\"type\":\"box\",\"id\":\"bar\",\"width\":80,\"height\":40,\"hidden\":\"{shown == 0}\"," \
      "\"children\":[{\"type\":\"button\",\"id\":\"go\",\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}}}}]}]}}"

/* The button's text as drawn: "" when its key has no value (SPEC: a key with no value prints nothing). */
static const char *button_text(void) { return rig_text("pw"); }

static void key_text_patched(const char *what, const char *state, const char *want)
{
    lumilang_report_t rep;
    esp_err_t err;
    int txt = record_of("txt");
    render_t r = patch_state(state, &rep, &err);
    start(what);
    if (err != ESP_OK || rebuilt(&r) || record_of("txt") != txt || strcmp(button_text(), want))
        broke("%s, %d screen build(s), text %s (want %s).", esp_err_to_name(err), r.built, button_text(), want);
    else passed();
}

static void a_button_text_whose_key_leaves_prints_nothing_in_place(void)
{
    lumilang_report_t rep;
    world();
    render_and_drop(DOC_KEY_TEXT, "{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.a\"}", &rep);
    key_text_patched("a button's text whose key leaves the state prints nothing in place, building nothing",
                     "{\"time\":\"b\",\"shown\":1,\"verb\":\"go.a\"}", "");
    key_text_patched("and shown with its new text when the key comes back",
                     "{\"time\":\"c\",\"pw\":\"On\",\"shown\":1,\"verb\":\"go.a\"}", "On");
    world();
    render_and_drop(DOC_KEY_TEXT, "{\"time\":\"a\",\"shown\":1,\"verb\":\"go.a\"}", &rep);
    key_text_patched("a button built without its text's key shows it when the key comes, building nothing",
                     "{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.a\"}", "Power");
}

static void a_verb_that_moves_is_patched_in_place(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    lumilang_dump_record_t go = { 0 };
    world();
    render_and_drop(DOC_KEY_TEXT, "{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.a\"}", &rep);
    int builds = lumilang_builds_debug(), txt = record_of("txt"), pw = record_of("pw");
    patch_state("{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.b\"}", &rep, &err);
    const char *tap = rig_record("go", &go) ? go.tap : NULL;
    start("a bound verb that moves inside a subtree its `hidden` gates is patched in place, the screen kept");
    if (err != ESP_OK || lumilang_builds_debug() != builds || record_of("txt") != txt || record_of("pw") != pw || !tap || strcmp(tap, "go.b"))
        broke("%s, %d screen build(s), tap %s.", esp_err_to_name(err), lumilang_builds_debug() - builds, tap ? tap : "(none)");
    else passed();
}

/* @req UI-15 @req CAP-1 */
#define DOC_GATE_TICK \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\":\"box\",\"id\":\"bar\",\"width\":40,\"height\":20,\"hidden\":\"{shown == 0}\"," \
      "\"children\":[{\"type\":\"shapes\",\"width\":40,\"height\":20,\"children\":[" \
      "{\"type\": \"box\", \"width\": 4, \"height\": 4, \"at\": {\"x\": \"{g.uptime % 100}\", \"y\": 50}}]}]}]}}"
#define DOC_PAGES \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\": \"box\", \"id\": \"p0\", \"width\": 40, \"height\": 20, \"hidden\": \"{tab != 0}\"}," \
    "{\"type\": \"box\", \"id\": \"p1\", \"width\": 40, \"height\": 20, \"hidden\": \"{tab != 1}\"}]}}"

static void what_runs_stops_and_a_page_hides(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_GATE_TICK, "{\"shown\":1}", &rep);
    render_t r = patch_state("{\"shown\":0}", &rep, &err);
    rig_invalidated();
    rig_run(rig_now() + 1000);
    int redrawn = rig_invalidated();
    start("a subtree that animates stops redrawing when its `hidden` hides it");
    if (err != ESP_OK || rebuilt(&r) || shown("bar") || redrawn) broke("%s, built %d, bar %s, %d area(s) redrawn in a second.", esp_err_to_name(err), r.built,
                                                                    shown("bar") ? "shown" : "hidden", redrawn);
    else passed();

    world();
    render_and_drop(DOC_PAGES, "{\"tab\":0}", &rep);
    patch_state("{\"tab\":1}", &rep, &err);
    start("a page its key leaves is hidden and the next one shown");
    if (err != ESP_OK || shown("p0") || !shown("p1")) broke("%s, p0 %s.", esp_err_to_name(err), shown("p0") ? "shown" : "hidden");
    else passed();
}

/* @req DEV-3 @req UI-8 */
#define DOC_LAYER \
    "{\"lumilang\":1,\"root\":{\"type\": \"col\", \"children\": [{\"type\": \"label\", \"id\": \"txt\", \"text\": \"{time}\"}]}," \
    "\"layers\":[{\"id\": \"s\", \"hidden\": \"{open < 1}\", \"root\": {\"type\": \"label\", \"id\": \"in\", \"text\": \"{time}\"}}]}"

static void a_patch_on_a_page_with_a_layer_does_not_rebuild(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_LAYER, "{\"time\":\"a\",\"open\":1}", &rep);
    int in = record_of("in");
    render_t r = patch_state("{\"time\":\"b\",\"open\":1}", &rep, &err);
    start("a value under an open layer patches the screen and the layer, building nothing");
    if (err != ESP_OK || rebuilt(&r) || in < 0 || record_of("in") != in || strcmp(rig_text("in"), "b") || strcmp(rig_text("txt"), "b"))
        broke("%s, built %d, layer \"%s\", screen \"%s\".", esp_err_to_name(err), r.built, rig_text("in"), rig_text("txt"));
    else passed();
    patch_state("{\"time\":\"b\",\"open\":0}", &rep, &err);
    start("and dismissing the layer takes it away");
    if (err != ESP_OK || shown("in")) broke("%s, the layer is %s.", esp_err_to_name(err), shown("in") ? "still up" : "gone");
    else passed();
}

/* @req UI-8 */
static void a_layer_goes_with_its_screens_document(void)
{
    lumilang_report_t report;
    world();
    render_and_drop(DOC_LAYER, "{\"time\":\"a\",\"open\":1}", &report);
    bool layer_up = shown("in");
    rig_screen_replace();
    start("a layer is gone from the top layer once its screen's document is dropped");
    if (!layer_up || shown("in")) broke("the layer was %s, and is %s after.", layer_up ? "up" : "never up", shown("in") ? "still there" : "gone");
    else passed();
}

/* @req DEV-3 */
static void a_layer_load_leaves_the_screens_patch_recording(void)
{
    lumilang_report_t report, sheet_report;
    esp_err_t patched;
    world();
    render_and_drop(DOC, S_A, &report);
    esp_err_t drawn = lumilang_layer_load("high", DOC_EDITED, S_A, &sheet_report);
    render_t after = patch_state(S_B, &report, &patched);
    start("a layer loaded over the screen does not make the screen's next value rebuild");
    if (drawn != ESP_OK || patched != ESP_OK || rebuilt(&after) || strcmp(rig_text("txt"), "10:20:31"))
        broke("layer %s, patch %s, built %d, text \"%s\".", esp_err_to_name(drawn), esp_err_to_name(patched), after.built, rig_text("txt"));
    else passed();
}

/* @req DEV-21 */
static void a_render_reports_its_depth(void)
{
    lumilang_report_t report;
    world();
    render_and_drop(DOC, S_A, &report);
    start("a render reports the widget levels the document nests");
    if (report.depth < 2) broke("a column holding a label and a bar reports depth %d.", report.depth);
    else passed();
}

/* `levels` columns nested, the innermost holding a label; with `repeat`, the label stands in a repeat, a level more. */
static const char *nested(int levels, bool repeat)
{
    static char doc[2048];
    int at = snprintf(doc, sizeof doc, "{\"lumilang\":1,\"root\":");
    for (int level = 0; level < levels; level++) at += snprintf(doc + at, sizeof doc - (size_t) at, "{\"type\":\"col\",\"children\":[");
    at += snprintf(doc + at, sizeof doc - (size_t) at, repeat ? "{\"type\":\"repeat\",\"count\":2,\"children\":[{\"type\":\"text\",\"text\":\"x\"}]}"
                                                              : "{\"type\":\"text\",\"text\":\"x\"}");
    for (int level = 0; level < levels; level++) at += snprintf(doc + at, sizeof doc - (size_t) at, "]}");
    snprintf(doc + at, sizeof doc - (size_t) at, "}");
    return doc;
}

/* @req DEV-21 @req CAP-1 */
static void the_build_refuses_past_the_depth_limit_and_keeps_the_screen(void)
{
    lumilang_report_t report;
    world();
    esp_err_t at_limit = lumilang_load(nested(LUMILANG_MAX_DEPTH - 1, false), NULL, &report);
    int depth = report.depth;
    uint64_t up = lumilang_doc_id();
    esp_err_t past = lumilang_load(nested(LUMILANG_MAX_DEPTH, false), NULL, &report);
    esp_err_t repeated = lumilang_load(nested(LUMILANG_MAX_DEPTH - 1, true), NULL, &report);
    esp_err_t repeated_fits = lumilang_load(nested(LUMILANG_MAX_DEPTH - 2, true), NULL, &report);
    start("the build takes LUMILANG_MAX_DEPTH widget levels, refuses one more, a repeat counting as one, and keeps the screen");
    if (at_limit != ESP_OK || depth != LUMILANG_MAX_DEPTH || past != ESP_ERR_INVALID_SIZE || repeated != ESP_ERR_INVALID_SIZE || repeated_fits != ESP_OK || !up)
        broke("%d levels %s reporting depth %d, one more %s, a repeat at the limit %s, a repeat under it %s.", LUMILANG_MAX_DEPTH,
              esp_err_to_name(at_limit), depth, esp_err_to_name(past), esp_err_to_name(repeated), esp_err_to_name(repeated_fits));
    else passed();
}

/* @req UI-20 */
static void the_overlay_takes_a_state_without_a_load(void)
{
    lumilang_report_t report;
    world();
    esp_err_t loaded = lumilang_overlay_load("dev3", DOC, S_A, &report);
    rig_run(rig_now() + 5);
    lumilang_dump_record_t before = { 0 }, after = { 0 };
    bool shown = rig_record_in(rig_overlay(), "txt", &before);
    int builds = lumilang_builds_debug();
    esp_err_t patched = lumilang_overlay_patch(S_B);
    rig_run(rig_now() + 5);
    bool kept = rig_record_in(rig_overlay(), "txt", &after) && after.record == before.record;
    start("lumilang_overlay_patch() gives the overlay's document a state in place");
    if (loaded != ESP_OK || !shown || patched != ESP_OK || lumilang_builds_debug() != builds || !kept || !after.text || strcmp(after.text, "10:20:31"))
        broke("load %s, shown %d, patch %s, %d build(s), same record %d, text \"%s\".", esp_err_to_name(loaded), shown, esp_err_to_name(patched),
              lumilang_builds_debug() - builds, kept, after.text ? after.text : "(none)");
    else passed();
    lumilang_overlay_close();
    rig_run(rig_now() + 5);
    start("and with no overlay up it is refused");
    esp_err_t refused = lumilang_overlay_patch(S_A);
    if (refused != ESP_ERR_INVALID_STATE) broke("with none up it answered %s.", esp_err_to_name(refused));
    else passed();
}

#define DOC_HAS "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"id\":\"held\",\"text\":\"held\",\"hidden\":\"{!has(shown)}\"}]}}"

/* @req DEV-3 */
static void a_layer_patch_moves_only_the_keys_it_names(void)
{
    lumilang_report_t report;
    world();
    esp_err_t loaded = lumilang_overlay_load("dev3", DOC, S_A, &report);
    rig_run(rig_now() + 5);
    esp_err_t patched = lumilang_overlay_patch("{\"time\":\"10:20:31\"}");
    rig_run(rig_now() + 5);
    lumilang_dump_record_t text = { 0 }, bar = { 0 };
    bool read = rig_record_in(rig_overlay(), "txt", &text) && rig_record_in(rig_overlay(), "bar", &bar);
    start("a layer patch moves the keys it names and keeps every other");
    if (loaded != ESP_OK || patched != ESP_OK || !read || !text.text || strcmp(text.text, "10:20:31") || bar.hidden)
        broke("load %s, patch %s, read %d, text \"%s\", bar hidden %d.", esp_err_to_name(loaded), esp_err_to_name(patched), read,
              text.text ? text.text : "(none)", bar.hidden);
    else passed();
    lumilang_overlay_close();
    rig_run(rig_now() + 5);
    lumilang_overlay_load("dev3", DOC_HAS, S_A, &report);
    rig_run(rig_now() + 5);
    lumilang_dump_record_t held = { 0 };
    bool before = rig_record_in(rig_overlay(), "held", &held) && !held.hidden;
    esp_err_t removed = lumilang_overlay_patch("{\"shown\":null}");
    rig_run(rig_now() + 5);
    bool after = rig_record_in(rig_overlay(), "held", &held) && !held.hidden;   /* a hidden record is not dumped */
    start("and a null in a layer patch removes its key");
    if (removed != ESP_OK || !before || after) broke("patch %s, shown while held %d, shown once removed %d.", esp_err_to_name(removed), before, after);
    else passed();
    lumilang_overlay_close();
    rig_run(rig_now() + 5);
}

static char s_heard[16];
static void heard(const lumilang_event_t *event) { snprintf(s_heard, sizeof s_heard, "%s", event->verb ? event->verb : ""); }

/* The verb a tap at (`x`, `y`) reported; "" none. */
static const char *tapped(int32_t x, int32_t y)
{
    s_heard[0] = '\0';
    rig_tap(x, y);
    return s_heard;
}

#define DOC_TAPPED(verb) "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"" verb "\",\"width\":\"fill\",\"height\":\"fill\",\"on\":{\"tap\":\"" verb "\"}}}"
#define DOC_CORNER "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"corner\",\"width\":40,\"height\":40,\"on\":{\"tap\":\"corner\"}}}"

/* @req UI-162 */
static void the_layers_stack_in_their_named_order(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t row;
    world();
    lumilang_on_event(heard);
    rig_load(DOC_TAPPED("app"), NULL, &report);
    esp_err_t low = lumilang_layer_load("low", DOC_CORNER, NULL, &report), high = lumilang_layer_load("high", DOC_TAPPED("high"), NULL, &report);
    rig_run(rig_now() + 5);
    bool named = rig_record_in(rig_overlay(), "low", &row) && rig_record_in(rig_overlay(), "corner", &row) && rig_record_in(rig_overlay(), "high", &row);
    const char *centre = tapped(240, 160);
    start("a press goes to the topmost layer that takes it, and the dump names each layer's document by its layer");
    if (low != ESP_OK || high != ESP_OK || !named || strcmp(centre, "high"))
        broke("loads %s and %s, named %d, the tap went to \"%s\".", esp_err_to_name(low), esp_err_to_name(high), named, centre);
    else passed();
    lumilang_layer_close("high");
    rig_run(rig_now() + 5);
    bool gone = !rig_record_in(rig_overlay(), "high", &row), shown = rig_record_in(rig_overlay(), "corner", &row);
    int32_t x = (row.area.x1 + row.area.x2) / 2, y = (row.area.y1 + row.area.y2) / 2;
    char corner[sizeof s_heard];
    snprintf(corner, sizeof corner, "%s", tapped(x, y));
    const char *far = tapped(x < 240 ? 470 : 10, y < 160 ? 310 : 10);
    start("closed, a layer is off the glass, and a press the layer below leaves reaches the app");
    if (!gone || !shown || strcmp(far, "app") || strcmp(corner, "corner")) broke("gone %d, shown %d, the far tap went to \"%s\", the corner's to \"%s\".", gone, shown, far, corner);
    else passed();
    rig_load(DOC_TAPPED("other"), NULL, &report);
    start("the app replacing its document leaves a layer up");
    if (!rig_record_in(rig_overlay(), "corner", &row)) broke("the layer went with the app's document.");
    else passed();
    lumilang_layer_close("low");
    rig_run(rig_now() + 5);
    lumilang_on_event(NULL);
}

#define DOC_FLIP "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"box\",\"id\":\"flip\",\"width\":60,\"height\":60," \
    "\"checked\":\"{on == 1}\",\"style\":{\"background-color\":\"surface-2\",\"while\":[{\"state\":\"{held == 1}\"," \
    "\"background-color\":\"danger\",\"duration\":120}]}}]}}"

/* The middle pixel of the overlay's box `flip`, its looks settled; 0: none shown. */
static uint16_t flip_pixel(void)
{
    lumilang_dump_record_t box = { 0 };
    rig_run(rig_now() + 600);
    return rig_record_in(rig_overlay(), "flip", &box) ? rig_pixel((box.area.x1 + box.area.x2) / 2, (box.area.y1 + box.area.y2) / 2) : 0;
}

/* @req UI-66 @req DEV-3 */
static void a_layer_patch_reads_its_looks_in_its_own_state(void)
{
    static const char *const STATES[] = { "{\"on\":0,\"held\":0}", "{\"on\":1,\"held\":1}" };
    lumilang_report_t report;
    uint16_t fresh[2];
    world();
    rig_load(DOC_TAPPED("app"), NULL, &report);
    for (int target = 0; target < 2; target++) {
        lumilang_overlay_load("dev3", DOC_FLIP, STATES[target], &report);
        fresh[target] = flip_pixel();
        lumilang_overlay_close();
        rig_run(rig_now() + 5);
    }
    for (int target = 0; target < 2; target++) {
        lumilang_overlay_load("dev3", DOC_FLIP, STATES[!target], &report);
        flip_pixel();
        esp_err_t patched = lumilang_overlay_patch(STATES[target]);
        uint16_t now = flip_pixel();
        start(target ? "and the other way" : "a layer patch that flips `checked` and the key a `while` reads draws a fresh load's look");
        if (fresh[0] == fresh[1] || patched != ESP_OK || now != fresh[target])
            broke("patch %s to %s: pixel %04x, a fresh load's %04x (the other state's %04x).", esp_err_to_name(patched), STATES[target], now,
                  fresh[target], fresh[!target]);
        else passed();
        lumilang_overlay_close();
        rig_run(rig_now() + 5);
    }
}

/* A keyed list realised as it scrolls, its rooms 12 mm each. */
#define DOC_ROOMS "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[{\"type\":\"col\"," \
    "\"id\":\"rooms\",\"width\":\"fill\",\"height\":\"fill\",\"scroll\":\"y\",\"gap\":0,\"each\":{\"$\":\"rooms\",\"limit\":60," \
    "\"overflow\":\"scroll\",\"overscan\":1},\"children\":[{\"type\":\"button\",\"width\":\"fill\",\"height\":\"12mm\",\"text\":\"{.key}\"}]}]}}"

/* Rooms r0 to r19 by their keys, `first` (NULL: none) before them. */
static const char *rooms_state(const char *first)
{
    static char text[320];   /* 21 rooms of {"key":"r19"} and a comma, in {"rooms":[...]} */
    int length = snprintf(text, sizeof text, "{\"rooms\":[");
    if (first) length += snprintf(text + length, sizeof text - (size_t) length, "{\"key\":\"%s\"},", first);
    for (int room = 0; room < 20; room++)
        length += snprintf(text + length, sizeof text - (size_t) length, "%s{\"key\":\"r%d\"}", room ? "," : "", room);
    snprintf(text + length, sizeof text - (size_t) length, "]}");
    return text;
}

/* The key of the room leading the overlay's list in `key`, and how far its view lies into it; false: none shown. */
static bool rooms_lead(char key[8], int32_t *into)
{
    lumilang_dump_record_t list = { 0 }, row;
    if (!rig_record_in(rig_overlay(), "rooms", &list) || !list.virt) return false;
    int first = ((const lumilang_virt_t *) list.virt)->view_first;
    for (int index = 0; lumilang_dump_row(true, index, &row); index++)
        if (row.item == first && row.text) {
            snprintf(key, 8, "%s", row.text);
            *into = list.area.y1 - row.area.y1;
            return true;
        }
    return false;
}

/* `document` up in the overlay over the app, its list "rooms" scrolled 420 px. */
static void overlay_scrolled(const char *document)
{
    lumilang_report_t report;
    world();
    rig_load(DOC_TAPPED("app"), NULL, &report);
    lumilang_overlay_load("dev3", document, rooms_state(NULL), &report);
    rig_run(rig_now() + 5);
    void *list = lumilang_tree_scroller_debug("rooms", 5);
    if (list) lumilang_tree_scroll_debug(list, 420, NULL);
    rig_run(rig_now() + 5);
}

/* The overlay's rooms scrolled; true: a room past the first leads them, named in `key`. */
static bool rooms_scrolled(char key[8], int32_t *into)
{
    overlay_scrolled(DOC_ROOMS);
    return rooms_lead(key, into) && strcmp(key, "r0");
}

/* @req HA-2 */
static void a_layer_patch_keeps_its_lists_lead_item(void)
{
    char before[8] = "", after[8] = "";
    int32_t into_before = 0, into_after = 0;
    bool led = rooms_scrolled(before, &into_before);
    esp_err_t patched = lumilang_overlay_patch(rooms_state("new"));
    rig_run(rig_now() + 5);
    bool leads = rooms_lead(after, &into_after);
    start("a layer's scrolled list keeps the item that led it when a patch inserts one before it");
    if (!led || patched != ESP_OK || !leads || strcmp(after, before) || into_after != into_before)
        broke("scrolled to %s, %d px into it; patch %s; then %s, %d px into it.", led ? before : "(none)", (int) into_before,
              esp_err_to_name(patched), leads ? after : "(none)", (int) into_after);
    else passed();
    lumilang_overlay_close();
    rig_run(rig_now() + 5);
}

/* @req HA-2 */
static void a_layer_loaded_again_keeps_its_place_until_it_is_closed(void)
{
    lumilang_report_t report;
    char before[8] = "", again[8] = "", reopened[8] = "";
    int32_t into_before = 0, into_again = 0, into_reopened = 0;
    bool led = rooms_scrolled(before, &into_before);
    esp_err_t loaded = lumilang_overlay_load("dev3", DOC_ROOMS, rooms_state("new"), &report);
    rig_run(rig_now() + 5);
    bool leads = rooms_lead(again, &into_again);
    lumilang_overlay_close();
    esp_err_t opened = lumilang_overlay_load("dev3", DOC_ROOMS, rooms_state(NULL), &report);
    rig_run(rig_now() + 5);
    bool shows = rooms_lead(reopened, &into_reopened);
    start("a layer loaded again keeps the item that led its list, and one closed first starts at its top");
    if (!led || loaded != ESP_OK || !leads || strcmp(again, before) || into_again != into_before
        || opened != ESP_OK || !shows || strcmp(reopened, "r0") || into_reopened)
        broke("scrolled to %s, %d px into it; loaded again (%s) %s, %d px; closed and opened (%s) %s, %d px.", led ? before : "(none)",
              (int) into_before, esp_err_to_name(loaded), leads ? again : "(none)", (int) into_again, esp_err_to_name(opened),
              shows ? reopened : "(none)", (int) into_reopened);
    else passed();
    lumilang_overlay_close();
    rig_run(rig_now() + 5);
}

/* The rooms under a document layer of its own, which a layer's records never hold: showing it takes a build. */
#define DOC_ASKED_ROOMS "{\"lumilang\":1,\"layers\":[{\"id\":\"ask\",\"hidden\":\"{!has(ask)}\",\"root\":{\"type\":\"label\",\"text\":\"?\"}}]," \
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[{\"type\":\"col\",\"id\":\"rooms\",\"width\":\"fill\"," \
    "\"height\":\"fill\",\"scroll\":\"y\",\"gap\":0,\"each\":{\"$\":\"rooms\",\"limit\":60}," \
    "\"children\":[{\"type\":\"button\",\"width\":\"fill\",\"height\":\"12mm\",\"text\":\"{.key}\"}]}]}}"

/* Where room `key`'s row starts on the glass; INT32_MIN with none. */
static int32_t room_top(const char *key)
{
    lumilang_dump_record_t row;
    for (int index = 0; lumilang_dump_row(true, index, &row); index++)
        if (row.text && !strcmp(row.text, key)) return row.area.y1;
    return INT32_MIN;
}

/* @req HA-2 */
static void a_layer_built_again_by_a_patch_keeps_its_place(void)
{
    overlay_scrolled(DOC_ASKED_ROOMS);
    int32_t before = room_top("r10");
    esp_err_t patched = lumilang_overlay_patch("{\"ask\":1}");
    rig_run(rig_now() + 5);
    int32_t after = room_top("r10");
    start("a layer built again by a patch keeps its list where it was scrolled");
    if (before == INT32_MIN || patched != ESP_OK || after != before)
        broke("row r10 at %d; patch %s; then at %d.", (int) before, esp_err_to_name(patched), (int) after);
    else passed();
    lumilang_overlay_close();
    rig_run(rig_now() + 5);
}

typedef struct { size_t heap; uint32_t blocks; } held_t;

/* Held, exactly: C heap bytes counted, LVGL's pool in blocks (mallinfo2() moves with glibc's cache, pool bytes with fit). */
static held_t held_now(void)
{
    cmp_heap_t heap;
    cmp_heap_read(&heap);
    return (held_t) { heap.live, rig_pool_blocks() };
}

/* @req UI-162 @req DEV-3 */
static void a_closed_layer_holds_nothing(void)
{
    lumilang_report_t report;
    world();
    rig_load(DOC_TAPPED("app"), NULL, &report);
    held_t closed = { 0 }, up = { 0 }, worst = { 0 };
    int refused = 0;
    for (int cycle = 0; cycle <= 5; cycle++) {   /* cycle 0 first: a first build allocates what every later one reuses */
        lumilang_layer_load("low", DOC, S_A, &report);
        refused += lumilang_layer_patch("low", "{\"time\":\"10:20:31\"}") != ESP_OK;   /* merged into the layer's state */
        rig_run(rig_now() + 5);
        up = held_now();
        lumilang_layer_close("low");
        rig_run(rig_now() + 5);
        held_t now = held_now();
        if (!cycle) closed = now;
        if (now.heap > worst.heap) worst.heap = now.heap;
        if (now.blocks > worst.blocks) worst.blocks = now.blocks;
    }
    start("a layer with no document up holds none, over five loads each patched");
    printf("  C heap %zu B closed, %zu B up, at most %zu B closed again; LVGL pool %u, %u, at most %u blocks [host, 480x320]\n",
           closed.heap, up.heap, worst.heap, closed.blocks, up.blocks, worst.blocks);
    if (refused || up.heap <= closed.heap || worst.heap > closed.heap || worst.blocks > closed.blocks)
        broke("%d patch(es) refused; heap %zu, %zu, %zu B; pool %u, %u, %u blocks.", refused, closed.heap, up.heap, worst.heap, closed.blocks,
              up.blocks, worst.blocks);
    else passed();
    start("a load, patch or close naming no layer is refused, and so is a patch with none up");
    esp_err_t nowhere = lumilang_layer_load("nowhere", DOC_CORNER, NULL, &report), empty = lumilang_layer_patch("low", "{}");
    lumilang_layer_close("nowhere");
    if (nowhere != ESP_ERR_INVALID_ARG || lumilang_layer_patch("nowhere", "{}") != ESP_ERR_INVALID_STATE || empty != ESP_ERR_INVALID_STATE)
        broke("load %s, patch with none up %s.", esp_err_to_name(nowhere), esp_err_to_name(empty));
    else passed();
    start("the layers are named once");
    if (lumilang_layers_name((const char *const[]) { "again" }, 1) != ESP_ERR_INVALID_ARG) broke("a second naming was taken.");
    else passed();
}

#define DOC_PICTURE "{\"lumilang\":1,\"root\":{\"type\":\"image\",\"id\":\"pic\",\"src\":\"https://example.invalid/a.png\",\"width\":40,\"height\":40}}"

/* The slots the host is asked to fetch a picture into. */
static int pictures_wanted(void)
{
    lumilang_image_want_t want;
    int count = 0;
    while (lumilang_image_want((size_t) count, &want)) count++;
    return count;
}

/* @req UI-162 */
static void two_layers_showing_one_picture_fetch_it_each(void)
{
    lumilang_report_t report;
    world();
    rig_load(DOC_TAPPED("app"), NULL, &report);
    esp_err_t low = lumilang_layer_load("low", DOC_PICTURE, NULL, &report), high = lumilang_layer_load("high", DOC_PICTURE, NULL, &report);
    rig_run(rig_now() + 5);
    int both = pictures_wanted();
    lumilang_layer_close("low");
    rig_run(rig_now() + 5);
    int one = pictures_wanted();
    lumilang_layer_close("high");
    rig_run(rig_now() + 5);
    start("two layers up showing one picture each have a slot the host fetches into, and one closing keeps the other's");
    if (low != ESP_OK || high != ESP_OK || both != 2 || one != 1 || pictures_wanted())
        broke("loads %s and %s, %d slot(s) with both up (want 2), %d with one (want 1), %d with none.", esp_err_to_name(low),
              esp_err_to_name(high), both, one, pictures_wanted());
    else passed();
}

/* longer than every other link here: a slot left at a reused address is swapped for this one and must still grow the heap */
#define DOC_LONG_LINK "{\"lumilang\":1,\"root\":{\"type\":\"image\",\"src\":\"https://example.invalid/closed-layer.png\",\"width\":40,\"height\":40}}"

/* @req UI-162 @req PLG-95 */
static void a_closed_layer_frees_its_link_slot(void)
{
    lumilang_report_t report;
    world();
    rig_load(DOC_TAPPED("app"), NULL, &report);
    lumilang_layer_load("low", DOC_CORNER, NULL, &report);   /* warm up: what a first load allocates stays */
    lumilang_layer_close("low");
    rig_run(rig_now() + 5);
    size_t before = held_now().heap;
    esp_err_t drawn = lumilang_layer_load("low", DOC_LONG_LINK, NULL, &report);
    rig_run(rig_now() + 5);
    int wanted = pictures_wanted();
    lumilang_layer_close("low");
    rig_run(rig_now() + 5);
    size_t after = held_now().heap;   /* closed, the host is asked for no slot, freed or not: only the heap tells */
    start("a closed layer's link picture leaves no slot allocated");
    if (drawn != ESP_OK || wanted != 1 || after > before)
        broke("load %s, %d slot(s) asked for with it up (want 1), C heap %zu B before and %zu B closed.", esp_err_to_name(drawn),
              wanted, before, after);
    else passed();
}

#define DOC_HIDDEN_PICTURE \
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"image\",\"id\":\"first\",\"src\":\"https://example.invalid/a.png\",\"width\":40,\"height\":40}," \
    "{\"type\":\"box\",\"id\":\"away\",\"hidden\":\"{away == 1}\",\"children\":[" \
    "{\"type\":\"image\",\"id\":\"pic\",\"src\":\"https://example.invalid/b.png\",\"width\":40,\"height\":40}]}," \
    "{\"type\":\"label\",\"id\":\"txt\",\"text\":\"after\"}]}}"

/* @req PLG-95 */
static void a_hidden_parts_link_picture_takes_no_slot_until_it_shows(void)
{
    lumilang_report_t report;
    esp_err_t status;
    world();
    rig_load(DOC_HIDDEN_PICTURE, "{\"away\":1}", &report);
    rig_run(rig_now() + 5);
    int hidden = pictures_wanted();
    bool text_kept = !strcmp(rig_text("txt"), "after");
    patch_state("{\"away\":0}", &report, &status);
    rig_run(rig_now() + 5);
    int showing = pictures_wanted();
    start("a link picture in a hidden part has no slot that names the record after it, and the part showing takes one");
    if (hidden != 1 || !text_kept || showing != 2)
        broke("%d slot(s) asked for with the picture hidden (want the first picture's 1), the label after it %s, %d with it shown (want 2).",
              hidden, text_kept ? "kept" : "lost", showing);
    else passed();
}

#define DOC_SHAPES(id) "{\"lumilang\":1,\"root\":{\"type\":\"shapes\",\"id\":\"" id "\",\"width\":40,\"height\":20,\"children\":[{\"type\":\"box\",\"width\":4,\"height\":4}]}}"
#define DOC_COVER(opacity) "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"id\":\"cover\",\"width\":\"fill\",\"height\":\"fill\",\"style\":{\"background-color\":\"#204060\",\"background-opacity\":" opacity "}}}"

/* The shapes drawn while layer `high` loads `doc`, which draws the whole glass again; UINT32_MAX: the load was refused. */
static uint32_t shapes_drawn_under(const char *doc)
{
    lumilang_report_t report;
    uint32_t before = lumilang_shapes_drawn;
    if (lumilang_layer_load("high", doc, NULL, &report) != ESP_OK) return UINT32_MAX;
    rig_run(rig_now() + 5);
    return lumilang_shapes_drawn - before;
}

/* @req UI-22 @req UI-162 */
static void a_layer_that_covers_the_glass_hides_what_lies_beneath(void)
{
    lumilang_report_t report;
    world();
    rig_load(DOC_SHAPES("app"), NULL, &report);
    lumilang_layer_load("low", DOC_SHAPES("low"), NULL, &report);
    rig_run(rig_now() + 5);
    uint32_t corner = shapes_drawn_under(DOC_CORNER), cover = shapes_drawn_under(DOC_COVER("100"));
    uint32_t see_through = shapes_drawn_under(DOC_COVER("50")), before = lumilang_shapes_drawn;
    lumilang_layer_close("high");
    rig_run(rig_now() + 5);
    uint32_t closed = lumilang_shapes_drawn - before;
    start("under a layer that covers the glass opaquely neither the app nor a lower layer is drawn; a corner or a see-through one hides nothing");
    if (corner != 2 || cover || see_through != 2 || closed != 2)
        broke("shapes drawn (want 2, 0, 2, 2): %u under a corner, %u under the cover, %u under a see-through one, %u once it closed.", corner, cover, see_through, closed);
    else passed();
    lumilang_layer_close("low");
    rig_run(rig_now() + 5);
}

/* @req UI-162 */
static void a_layer_stays_up_when_the_screen_is_swapped(void)
{
    lumilang_report_t report;
    world();
    rig_load(DOC_SHAPES("app"), NULL, &report);
    lumilang_layer_load("low", DOC_SHAPES("low"), NULL, &report);
    rig_run(rig_now() + 5);
    uint32_t before = lumilang_shapes_drawn;
    rig_screen_replace();
    rig_run(rig_now() + 5);
    uint32_t swapped = lumilang_shapes_drawn - before;
    before = lumilang_shapes_drawn;
    rig_load(DOC_SHAPES("next"), NULL, &report);
    rig_run(rig_now() + 5);
    uint32_t loaded = lumilang_shapes_drawn - before;
    esp_err_t patched = lumilang_layer_patch("low", "{}");
    start("a layer up when the screen is swapped stays up and drawn, over the next app too");
    if (swapped != 1 || loaded != 2 || patched != ESP_OK)
        broke("shapes drawn (want 1, 2): %u once the screen was swapped, %u over the next app; a patch %s.", swapped, loaded, esp_err_to_name(patched));
    else passed();
    lumilang_layer_close("low");
    rig_run(rig_now() + 5);
}

/* @req CAP-6 */
static void a_streamed_document_is_the_same_document(void)
{
    lumilang_report_t rep;
    world();
    render_and_drop(DOC, S_A, &rep);
    int nodes = rep.nodes;
    uint64_t text_id = lumilang_doc_id();
    const plug_doc_ops_t *ops = &plug_doc_luminode_ops;
    plug_doc_reader_t *reader = ops->begin(true);
    size_t length = strlen(DOC);
    for (size_t at = 0; reader && at < length; at += 5) ops->feed(reader, DOC + at, length - at < 5 ? length - at : 5);
    plug_doc_err_t why = { "", 0, 0 };
    plug_doc_t *doc = reader ? ops->end(reader, &why) : NULL;
    uint64_t fingerprint = 0;
    size_t size = 0;
    luminode_doc_t *tree = doc ? plug_doc_unwrap(doc, &fingerprint, &size) : NULL;
    world();
    esp_err_t err = lumilang_load_parsed(tree, fingerprint, size, S_A, &rep);
    rig_run(rig_now() + 5);
    start("a document read in five-byte pieces renders as its text does");
    if (err != ESP_OK || rep.nodes != nodes || lumilang_doc_id() != text_id) {
        broke("read in pieces: %s (%s), %d nodes (want %d), id %llx (want %llx).", esp_err_to_name(err), why.why, rep.nodes, nodes,
              (unsigned long long) lumilang_doc_id(), (unsigned long long) text_id);
    } else {
        render_t again = render(DOC, S_B, &rep);
        if (rebuilt(&again)) broke("its text afterwards built %d screen(s).", again.built);
        else passed();
    }
}

static luminode_doc_t *tree_of(const char *json) { return luminode_parse(json, strlen(json), NULL); }

/* @req CAP-6 */
static void a_state_given_as_a_tree_is_the_state(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC, S_A, &rep);
    int nodes = rep.nodes;
    lumilang_state_give(tree_of(S_B));
    render_t r = patch_state(lumilang_state_tree, &rep, &err);
    start("a state given as a tree patches in place as its text does");
    if (err != ESP_OK || rebuilt(&r) || strcmp(rig_text("txt"), "10:20:31"))
        broke("given as a tree: %s, built %d, text \"%s\".", esp_err_to_name(err), r.built, rig_text("txt"));
    else passed();
    lumilang_state_give(tree_of(S_HIDDEN));
    r = patch_state(lumilang_state_tree, &rep, &err);
    start("and a structural one given as a tree is patched in place too");
    if (err != ESP_OK || rebuilt(&r) || shown("bar") || rep.nodes != nodes)
        broke("a structural tree state: %s, built %d, bar %s, %d nodes (want %d).", esp_err_to_name(err), r.built, shown("bar") ? "still up" : "gone", rep.nodes, nodes);
    else passed();
}

/* @req SEC-7 */
static void a_refused_document_says_where(void)
{
    lumilang_report_t rep;
    world();
    esp_err_t err = lumilang_load("{\n\"lumilang\":1,}", NULL, &rep);
    start("a document that does not parse is refused at its line and column");
    if (err == ESP_OK || rep.err_line != 2 || rep.err_col != 11) broke("%s at %d:%d, want a refusal at 2:11.", esp_err_to_name(err), rep.err_line, rep.err_col);
    else passed();
}

/* `outside` shares no key bucket with home, people or t (key_hash_bucket): a shared one reads a list again. @req UI-132 */
#define DOC_TEXT_LIST \
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\": \"label\", \"id\": \"n\", \"text\": \"home {home} of {people}\"}," \
    "{\"type\": \"label\", \"id\": \"t\", \"text\": \"{pad(floor(t / 60), 2)}:{pad(wrap(t, 60), 2)}\"}," \
    "{\"type\": \"button\", \"id\": \"b\", \"text\": \"Go {fixed(home, 1)}\"}," \
    "{\"type\": \"label\", \"id\": \"outside\", \"text\": \"{outside}\"}]}}"

static void a_text_list_patches_in_place_and_reads_only_its_keys(void)
{
    lumilang_report_t report;
    esp_err_t status;
    uint32_t skipped = 0, missed = 0, skipped_before, missed_before;
    world();
    lumilang_keys_debug_verify(true);
    rig_load(DOC_TEXT_LIST, "{\"home\":2,\"people\":4,\"t\":425,\"outside\":1}", &report);
    start("a text list builds joined: keys, expressions with digits, a step");
    if (strcmp(rig_text("n"), "home 2 of 4") || strcmp(rig_text("t"), "07:05") || strcmp(rig_text("b"), "Go 2.0"))
        broke("the lists read \"%s\", \"%s\", \"%s\".", rig_text("n"), rig_text("t"), rig_text("b"));
    else passed();
    render_t patched = patch_state("{\"home\":3,\"people\":4,\"t\":65,\"outside\":1}", &report, &status);
    start("a state that moved their keys patches them in place, building nothing");
    if (status != ESP_OK || rebuilt(&patched) || strcmp(rig_text("n"), "home 3 of 4") || strcmp(rig_text("t"), "01:05") || strcmp(rig_text("b"), "Go 3.0"))
        broke("%s, built %d: \"%s\", \"%s\", \"%s\".", esp_err_to_name(status), patched.built, rig_text("n"), rig_text("t"), rig_text("b"));
    else passed();
    lumilang_keys_debug_counts(&skipped_before, &missed_before);
    patched = patch_state("{\"home\":3,\"people\":4,\"t\":65,\"outside\":2}", &report, &status);
    lumilang_keys_debug_counts(&skipped, &missed);
    start("a state that moved another key passes every list over, and reading them anyway finds nothing moved");
    if (status != ESP_OK || rebuilt(&patched) || skipped - skipped_before < 3 || strcmp(rig_text("n"), "home 3 of 4") || strcmp(rig_text("t"), "01:05")
        || strcmp(rig_text("b"), "Go 3.0"))
        broke("%s: %u passed over (want 3 at least), the lists read \"%s\", \"%s\", \"%s\".", esp_err_to_name(status), (unsigned) (skipped - skipped_before),
              rig_text("n"), rig_text("t"), rig_text("b"));
    else passed();
    lumilang_keys_debug_verify(false);
}

static void a_text_list_key_with_no_value_prints_nothing_in_place(void)
{
    lumilang_report_t report;
    esp_err_t status;
    world();
    rig_load(DOC_TEXT_LIST, "{\"home\":3,\"people\":4,\"t\":65,\"outside\":2}", &report);
    patch_state("{\"home\":3,\"t\":65,\"outside\":2}", &report, &status);
    start("a key with no value prints nothing, in place");
    if (strcmp(rig_text("n"), "home 3 of ")) broke("the list reads \"%s\".", rig_text("n"));
    else passed();
}

int main(void)
{
    printf("DEV-3 — \"updating a subject redraws only the widgets bound to it\"\n\n");
    lumilang_layers_name((const char *const[]) { "low", "sys_overlay", "high" }, 3);
    a_state_only_change_does_not_rebuild_the_tree();
    a_state_only_change_updates_the_widgets_bound_to_it();
    a_checked_flip_patches_without_rebuilding();
    a_conditional_flip_is_patched_in_place();
    a_conditional_style_class_is_patched_in_place();
    a_border_pick_patches_in_place();
    if (getenv("LUMILANG_WAITING")) an_each_changing_length_patches_its_rows();
    else printf("  WAIT  an `each` growing in place builds the screen (a records gap, display-fleet#4178); LUMILANG_WAITING=1 runs it\n");
    a_value_beside_a_list_patches_without_rebuilding();
    a_changed_document_falls_back_to_a_rebuild();
    bound_heights();
    a_state_patch_needs_no_document_text();
    a_structural_state_is_patched_from_the_parsed_tree();
    the_same_text_is_patched_without_parsing_it_again();
    a_hidden_flip_hides_only_that_subtree();
    flipping_back_shows_the_same_subtree();
    the_subtree_it_shows_is_patched_like_the_rest();
    a_gate_after_a_connector_screen_hides_in_place();
    a_button_text_whose_key_leaves_prints_nothing_in_place();
    a_text_list_patches_in_place_and_reads_only_its_keys();
    a_text_list_key_with_no_value_prints_nothing_in_place();
    a_verb_that_moves_is_patched_in_place();
    what_runs_stops_and_a_page_hides();
    a_patch_on_a_page_with_a_layer_does_not_rebuild();
    a_layer_goes_with_its_screens_document();
    a_layer_load_leaves_the_screens_patch_recording();
    a_render_reports_its_depth();
    the_build_refuses_past_the_depth_limit_and_keeps_the_screen();
    the_overlay_takes_a_state_without_a_load();
    a_layer_patch_moves_only_the_keys_it_names();
    a_layer_patch_reads_its_looks_in_its_own_state();
    a_layer_patch_keeps_its_lists_lead_item();
    a_layer_loaded_again_keeps_its_place_until_it_is_closed();
    a_layer_built_again_by_a_patch_keeps_its_place();
    the_layers_stack_in_their_named_order();
    a_closed_layer_holds_nothing();
    two_layers_showing_one_picture_fetch_it_each();
    a_closed_layer_frees_its_link_slot();
    a_hidden_parts_link_picture_takes_no_slot_until_it_shows();
    a_layer_that_covers_the_glass_hides_what_lies_beneath();
    a_layer_stays_up_when_the_screen_is_swapped();
    a_streamed_document_is_the_same_document();
    a_state_given_as_a_tree_is_the_state();
    a_refused_document_says_where();
    a_look_sets_an_arcs_strokes();
    printf("\nDEV-3: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
