/* UI-51 on the records build, read from the dump's rows: a `repeat` builds its children `count` times in place (SPEC
 * "Repeat"), `at` centres a widget at a percent of its box's content ("Place by position"), a unit in `at` reads 0,
 * counted ("Coordinates"), and a value of another kind reads its place's default, counted (UI-142).
 *
 *     python3 panel/test/test_lumilang_repeat.py
 */
#include <stdlib.h>

#include "lumilang_records_rig.h"

/* Three instances, one template: each slat's own `height` is `i == sel ? 80 : 20`, reading both `i` (bound by `repeat`)
 * and `sel` (a state key), so one document proves both halves of UI-51's accepts. */
static const char *DOC_REPEAT =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"children\":["
      "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,"
      "\"height\":\"{i == sel ? 80 : 20}\"}]}]}}";
#define S_SEL0 "{\"sel\":0}"
/* Same `sel`, a state key the expression never reads changed. */
#define S_SEL0_NOISE "{\"sel\":0,\"noise\":1}"
/* No instance matches `sel`: every slat falls to 20. */
#define S_SEL_NONE "{\"sel\":9}"
#define S_SEL2 "{\"sel\":2}"

/* The shown record `id`'s height in px; -1 when none is shown. */
static int32_t tall(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) ? row.area.y2 - row.area.y1 + 1 : -1;
}

static bool shown(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row);
}

/* `doc` loaded with `state` and drawn; whether that built a screen (a patch builds none) or put another one up. */
static bool rebuilds(const char *doc, const char *state, lumilang_report_t *report)
{
    int built = lumilang_builds_debug();
    const void *screen = rig_screen();
    rig_load(doc, state, report);
    return lumilang_builds_debug() != built || rig_screen() != screen;
}

/* The three slats' own heights: every check below asks the same question of a different render. */
static void slat_heights(int32_t *h0, int32_t *h1, int32_t *h2)
{
    *h0 = tall("slat_0");
    *h1 = tall("slat_1");
    *h2 = tall("slat_2");
}

static void a_repeat_builds_n_instances_with_numbered_ids_and_per_instance_height(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_REPEAT, S_SEL0, &rep);

    start("a `repeat` block builds `count` instances with `<id>_<n>` ids");
    if (!shown("slat_0") || !shown("slat_1") || !shown("slat_2")) {
        broke("expected slat_0/slat_1/slat_2 on the glass; got %d/%d/%d", shown("slat_0"), shown("slat_1"), shown("slat_2"));
        return;
    }
    passed();

    start("and no fourth instance, no shared 'slat' id left on the template");
    if (shown("slat_3") || shown("slat")) broke("found an instance this document's `count`:3 should not have produced");
    else passed();

    start("each instance's own `h`-expr resolves against its OWN `i`");
    int32_t h0, h1, h2;
    slat_heights(&h0, &h1, &h2);
    if (h0 != 80 || h1 != 20 || h2 != 20)
        broke("sel=0 should give heights 80/20/20 for i=0/1/2; got %d/%d/%d", (int) h0, (int) h1, (int) h2);
    else
        passed();
}

static void a_repeat_stays_on_the_fast_patch_path(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_REPEAT, S_SEL0, &rep);

    start("a `repeat` document does not rebuild on an unrelated state change");
    if (rebuilds(DOC_REPEAT, S_SEL0_NOISE, &rep)) broke("a state key the expr never reads moved and a screen was built");
    else passed();

    start("and the heights this noise does not touch stay put");
    int32_t h0, h1, h2;
    slat_heights(&h0, &h1, &h2);
    if (h0 != 80 || h1 != 20 || h2 != 20)
        broke("an unrelated state change moved the heights: %d/%d/%d, want 80/20/20", (int) h0, (int) h1, (int) h2);
    else
        passed();
}

/* Moving which instance `sel` selects patches each instance from its own `i`, not one shared value. */
static void a_repeat_instance_patches_independently_of_its_siblings(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_REPEAT, S_SEL0, &rep);   /* 80/20/20 */

    bool rebuilt = rebuilds(DOC_REPEAT, S_SEL_NONE, &rep);   /* -> 20/20/20 */
    start("moving `sel` off instance 0 does not rebuild, and patches only it");
    int32_t h0, h1, h2;
    slat_heights(&h0, &h1, &h2);
    if (rebuilt) broke("a `repeat` instance's own bound `h` built a screen instead of patching");
    else if (h0 != 20 || h1 != 20 || h2 != 20) broke("sel=9 (no match) should give 20/20/20; got %d/%d/%d", (int) h0, (int) h1, (int) h2);
    else passed();

    rebuilt = rebuilds(DOC_REPEAT, S_SEL2, &rep);   /* -> 20/20/80 */
    start("moving `sel` onto instance 2 moves only instance 2");
    slat_heights(&h0, &h1, &h2);
    if (rebuilt) broke("patching `sel` onto a different instance built a screen");
    else if (h0 != 20 || h1 != 20 || h2 != 80)
        broke("sel=2 should give 20/20/80 (instance 0 must NOT have moved again, instance 1 must still not have moved); got %d/%d/%d",
              (int) h0, (int) h1, (int) h2);
    else passed();
}

/* Swapping to an unrelated document takes down all `count` instances, and swapping back builds them afresh. */
static const char *DOC_OTHER =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"solo\",\"text\":\"elsewhere\"}]}}";

static void a_repeat_document_tears_down_cleanly_when_swapped_for_another(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_REPEAT, S_SEL0, &rep);

    bool rebuilt = rebuilds(DOC_OTHER, "{}", &rep);
    start("swapping away from a `repeat` document tears down its instances");
    if (!rebuilt) broke("a completely different document built no screen");
    else if (shown("slat_0") || shown("slat_1") || shown("slat_2")) broke("a repeat instance survived a document swap that dropped it");
    else if (!shown("solo")) broke("the new document's own widget is missing after the swap");
    else passed();

    rebuilt = rebuilds(DOC_REPEAT, S_SEL0, &rep);
    start("and swapping back rebuilds a fresh set of instances");
    if (!rebuilt || !shown("slat_0") || !shown("slat_2")) broke("swapping back to the `repeat` document did not rebuild it");
    else passed();
}

/* The real caller (issue #787, lumilang/examples/window-blinds/): its template, a column per slat stacked in a `box`, a
 * spacer at the slat's top edge above the slat, at the real `count` (9). The spacer heights y(i) are computed
 * independently and pinned here as plain numbers; each slat is the rail minus its own. */
static const char *DOC_WINDOW_BLINDS =
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"children\":["
    "{\"type\":\"repeat\",\"count\":9,\"children\":["
    "{\"type\":\"col\",\"width\":40,\"height\":\"fill\","
      "\"gap\":0,\"children\":["
      "{\"type\":\"box\",\"id\":\"top\",\"height\":\"{max(max(0, "
        "i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch)}\"},"
      "{\"type\":\"box\",\"id\":\"slat\",\"height\":\"{max(edge0+9*pitch, 10) - round("
        "max(max(0, i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch))}\"}]}]}]}}";
#define S_WB_A "{\"edge0\":-20,\"pitch\":10}"   /* rail 70 */
#define S_WB_B "{\"edge0\":-60,\"pitch\":10}"   /* rail 30: squeezed */

/* y(i) on every spacer, and `bottom - y(i)` on the slat under it. */
static bool blinds_match(const int32_t *want, int32_t bottom)
{
    for (int slat_index = 0; slat_index < 9; slat_index++) {
        char top[8], slat[8];
        snprintf(top, sizeof top, "top_%d", slat_index);
        snprintf(slat, sizeof slat, "slat_%d", slat_index);
        if (!shown(top) || !shown(slat)) {
            broke("instance %d is missing from the glass", slat_index);
            return false;
        }
        if (tall(top) != want[slat_index] || tall(slat) != bottom - want[slat_index]) {
            broke("instance %d: top %d slat %d, want %d and %d", slat_index, (int) tall(top), (int) tall(slat),
                  (int) want[slat_index], (int) (bottom - want[slat_index]));
            return false;
        }
    }
    return true;
}

static void window_blinds_nine_slats_full_lifecycle(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_WINDOW_BLINDS, S_WB_A, &rep);

    static const int32_t want_a[9] = { 0, 0, 0, 10, 20, 30, 40, 50, 60 };
    start("the real window-blinds h-expr builds all 9 slats correctly");
    if (blinds_match(want_a, 70)) passed();

    bool rebuilt = rebuilds(DOC_WINDOW_BLINDS, S_WB_B, &rep);
    static const int32_t want_b[9] = { 0, 0, 0, 0, 0, 0, 4, 10, 20 };
    start("a drop/tilt-equivalent state change (edge0/pitch) patches all 9 without a rebuild");
    if (rebuilt) broke("edge0/pitch moved and a screen was built");
    else if (blinds_match(want_b, 30)) passed();

    rebuilt = rebuilds(DOC_OTHER, "{}", &rep);
    start("swapping away from window-blinds tears down all 9 instances");
    bool left = false;
    for (int slat_index = 0; slat_index < 9 && !left; slat_index++) {
        char id[8];
        snprintf(id, sizeof id, "slat_%d", slat_index);
        left = shown(id);
    }
    if (!rebuilt) broke("a completely different document built no screen");
    else if (left) broke("a repeat instance survived a document swap that dropped it");
    else if (!shown("solo")) broke("the new document's own widget is missing after the swap");
    else passed();
}

/* A `height`-expr reading a repeat's `binding` name keeps reading this instance's slot on a patch, not the top-level
 * state. @req UI-49 */
static const char *DOC_REPEAT_BINDING =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"binding\":{\"lv\":{\"$\":\"levels\"}},"
      "\"children\":[{\"type\": \"box\", \"id\": \"slat\", \"width\": 40, \"height\": \"{lv * 2}\"}]}]}}";

static void a_repeat_binding_name_in_h_survives_a_patch(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_REPEAT_BINDING, "{\"levels\":[10,20,30],\"noise\":0}", &rep);
    bool rebuilt = rebuilds(DOC_REPEAT_BINDING, "{\"levels\":[15,20,30],\"noise\":1}", &rep);
    int32_t h0, h1, h2;
    slat_heights(&h0, &h1, &h2);
    start("an h-expr reads its instance's binding slot on a patch too");
    if (rebuilt) broke("a levels change built a screen instead of patching");
    else if (h0 != 30 || h1 != 40 || h2 != 60) broke("levels 15/20/30 should give 30/40/60; got %d/%d/%d", (int) h0, (int) h1, (int) h2);
    else passed();
}

/* String arrays through repeat.binding: each label reads its own slot, and a hidden bound to a binding re-resolves in
 * its instance on a patch. */
static const char *DOC_LABELS =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"binding\":{\"name\":{\"$\":\"labels\"},"
      "\"off\":{\"$\":\"offs\"}},\"children\":["
      "{\"type\":\"label\",\"id\":\"lbl\",\"text\":\"{name}\","
      "\"hidden\":\"{off}\"}]}]}}";

static void a_repeat_binding_supplies_each_instance_s_text(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_LABELS, "{\"labels\":[\"a\",\"b\",\"c\"],\"offs\":[1,0,0]}", &rep);
    start("a string array in repeat.binding labels each instance from its own slot");
    if (strcmp(rig_text("lbl_1"), "b") || strcmp(rig_text("lbl_2"), "c"))
        broke("lbl_1/lbl_2 read '%s'/'%s', want 'b'/'c'", rig_text("lbl_1"), rig_text("lbl_2"));
    else
        passed();
    bool rebuilt = rebuilds(DOC_LABELS, "{\"labels\":[\"a\",\"x\",\"c\"],\"offs\":[1,0,0]}", &rep);
    start("a changed label array patches only its instance, the bound hidden read in scope");
    if (rebuilt) broke("a labels change built a screen");
    else if (strcmp(rig_text("lbl_1"), "x") || strcmp(rig_text("lbl_2"), "c") || shown("lbl_0"))
        broke("lbl_0 %s, lbl_1/lbl_2 read '%s'/'%s' after the patch, want hidden, 'x'/'c'", shown("lbl_0") ? "shown" : "hidden",
              rig_text("lbl_1"), rig_text("lbl_2"));
    else passed();
}

/* A verb per instance: the watch-launcher's shape, one template emitting eight verbs. */
static const char *DOC_VERBS =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"width\":\"fill\",\"height\":\"fill\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"binding\":{\"verb\":{\"$\":\"verbs\"}},\"children\":["
      "{\"type\":\"button\",\"id\":\"app\",\"text\":\"go\",\"width\":20,\"height\":20,"
      "\"at\":{\"radius\": 40, \"angle\": \"{i*360/total}\"},"
      "\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}}}}]}]}]}}";

/* The verb instance `instance` taps, or "(nothing)". */
static const char *app_verb(int instance)
{
    char id[8];
    snprintf(id, sizeof id, "app_%d", instance);
    lumilang_dump_record_t row;
    return rig_record(id, &row) && row.tap ? row.tap : "(nothing)";
}

#define S_VERBS "{\"verbs\":[\"open.mail\",\"open.maps\",\"open.music\"]}"

static void a_repeat_binding_supplies_each_instance_s_tap_verb(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_VERBS, S_VERBS, &rep);
    start("each instance's tap emits its own slot of the verb array");
    if (strcmp(app_verb(0), "open.mail") || strcmp(app_verb(2), "open.music")) broke("app_0/app_2 tap '%s'/'%s'", app_verb(0), app_verb(2));
    else passed();

    bool rebuilt = rebuilds(DOC_VERBS, S_VERBS, &rep);
    start("the identical state again builds nothing");
    if (rebuilt) broke("re-sending the same state built a screen");
    else passed();

    rig_load(DOC_VERBS, "{\"verbs\":[\"open.mail\",\"open.maps\",\"open.news\"]}", &rep);
    start("and a changed verb array has app_2 emit its new verb");
    if (strcmp(app_verb(2), "open.news") || strcmp(app_verb(1), "open.maps")) broke("app_1/app_2 tap '%s'/'%s'", app_verb(1), app_verb(2));
    else passed();
}

/* Two children, twice: a0 b0 a1 b1 in the parent, and nothing for the repeat. */
static const char *DOC_PAIRS =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"id\":\"host\",\"children\":["
    "{\"type\":\"repeat\",\"count\":2,\"children\":["
      "{\"type\":\"box\",\"id\":\"a\",\"width\":10,\"height\":10},"
      "{\"type\":\"box\",\"id\":\"b\",\"width\":10,\"height\":10}]}]}}";

static void a_repeat_of_two_children_builds_pairs_in_place(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_PAIRS, "{}", &rep);
    static const char *want[4] = { "a_0", "b_0", "a_1", "b_1" };
    const char *got[5] = { 0 };
    int host = -1, children = 0;
    lumilang_dump_record_t row;
    for (int index = 0; rig_row(index, &row); index++) {
        if (row.id && !strcmp(row.id, "host")) host = index;
        else if (host >= 0 && row.parent == host && children < 5) got[children++] = row.id;
    }
    start("a repeat of two children puts count pairs, in order, in its parent");
    if (children != 4) {
        broke("the column holds %d children, want 4 (and none for the repeat)", children);
        return;
    }
    for (int child = 0; child < 4; child++) {
        if (!got[child] || strcmp(got[child], want[child])) {
            broke("child %d is '%s', want '%s'", child, got[child] ? got[child] : "(none)", want[child]);
            return;
        }
    }
    passed();
}

/* `at`: polar and cartesian name the same point; the offset is from the content centre, inside the box's padding; a row
 * does not place it. */
static const char *DOC_AT =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"width\":120,\"height\":120,\"padding\":10,\"children\":["
      "{\"type\":\"box\",\"id\":\"polar\",\"width\":8,\"height\":8,\"at\":{\"radius\":40,\"angle\":90}},"
      "{\"type\":\"box\",\"id\":\"xy\",\"width\":8,\"height\":8,\"at\":[50,90]}]},"
    "{\"type\":\"row\",\"children\":["
      "{\"type\":\"box\",\"id\":\"inrow\",\"width\":8,\"height\":8,\"at\":[50,90]}]}]}}";

static void at_places_a_widget_from_its_box_centre(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_AT, "{}", &rep);
    int32_t px = -1, py = -1, cx = -1, cy = -1;
    bool polar = rig_offset("polar", &px, &py), xy = rig_offset("xy", &cx, &cy);
    start("`at` {radius 40, angle 90} and [50, 90] sit 40% of the content below its centre");
    if (!polar || !xy || px != 0 || py != 40 || cx != 0 || cy != 40)
        broke("offsets (%d,%d) and (%d,%d), want (0,40) for both in a 100 px content box", (int) px, (int) py, (int) cx, (int) cy);
    else
        passed();
    lumilang_dump_record_t row;
    bool in_row = rig_record("inrow", &row);
    start("and inside a row it is not placed, and is reported");
    if (!in_row || row.area.x1 != row.parent_box.x1 || row.area.y1 != row.parent_box.y1 || rep.ignored_props == 0)
        broke("the row child sits at (%d,%d) in a row at (%d,%d), %u ignored; want the row's start and some", (int) row.area.x1,
              (int) row.area.y1, (int) row.parent_box.x1, (int) row.parent_box.y1, (unsigned) rep.ignored_props);
    else
        passed();
}

/* `at` follows its box: a box whose height a state sets places its `at` child again at the new size, and a patch that
 * re-reads the height and finds it where it was redraws nothing. @req UI-51 */
static const char *DOC_AT_SIZED =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"width\":120,\"height\":\"{side + noise * 0}\",\"padding\":10,\"children\":["
      "{\"type\":\"box\",\"id\":\"xy\",\"width\":8,\"height\":8,\"at\":[50,90]}]}]}}";

static void at_follows_its_box_when_resized(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_AT_SIZED, "{\"side\":120,\"noise\":0}", &rep);
    bool rebuilt = rebuilds(DOC_AT_SIZED, "{\"side\":220,\"noise\":0}", &rep);
    int32_t x = -1, y = -1;
    rig_offset("xy", &x, &y);
    start("a resized box moves its `at` child: [50, 90] is 40% of the new 200 px content");
    if (rebuilt || x != 0 || y != 80) broke("offset (%d,%d)%s, want (0,80) by a patch", (int) x, (int) y, rebuilt ? " after a build" : "");
    else passed();
    lumilang_load(DOC_AT_SIZED, "{\"side\":220,\"noise\":1}", &rep);
    int asked = rig_invalidated();
    rig_run(rig_now() + 5);
    rig_offset("xy", &x, &y);
    start("and a patch that leaves its size unchanged redraws nothing");
    if (asked || x != 0 || y != 80) broke("%d area(s) asked to redraw, offset (%d,%d)", asked, (int) x, (int) y);
    else passed();
}

/* Each row's record placed as `at` wants it, one check a row named by its id. */
typedef struct { const char *id; int32_t x, y; } placed_t;
static void offsets_match(const placed_t *want, unsigned rows, int box)
{
    for (unsigned row = 0; row < rows; row++) {
        int32_t x = 1, y = 1;
        bool placed = rig_offset(want[row].id, &x, &y);
        start(want[row].id);
        if (!placed || x != want[row].x || y != want[row].y)
            broke("offset (%d,%d), want (%d,%d) in a %d px box", (int) x, (int) y, (int) want[row].x, (int) want[row].y, box);
        else passed();
    }
}

/* A written `at` is read as the decimal it is: held to 0-100, rounded half away exactly; an exponent goes through the
 * double as before. @req UI-51 */
static const char *DOC_AT_WRITTEN =
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":1375,\"height\":1375,\"padding\":0,\"children\":["
      "{\"type\":\"box\",\"id\":\"half\",\"width\":8,\"height\":8,\"at\":[3.2,96.8]},"
      "{\"type\":\"box\",\"id\":\"held\",\"width\":8,\"height\":8,\"at\":[-0.5,100.25]},"
      "{\"type\":\"box\",\"id\":\"exponent\",\"width\":8,\"height\":8,\"at\":[5e1,50.0000001]},"
      "{\"type\":\"box\",\"id\":\"whole\",\"width\":8,\"height\":8,\"at\":{\"x\":0,\"y\":100}}]}}";

static void a_written_at_rounds_exactly(void)
{
    lumilang_report_t rep;
    world();
    rig_load(DOC_AT_WRITTEN, "{}", &rep);
    static const placed_t want[] = {
        { "half", -644, 644 }, { "held", -688, 688 }, { "exponent", 0, 0 }, { "whole", -688, 688 },
    };
    offsets_match(want, sizeof want / sizeof want[0], 1375);
}

/* `at` is percent of the box, so a `%` or `mm` on a number in a coordinate is no unit there: the coordinate reads 0,
 * counted, where it once drew at 0.3 % and at the millimetres as percent. @req UI-139 */
static const char *DOC_AT_UNITS =
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":["
      "{\"type\":\"repeat\",\"count\":3,\"children\":["
        "{\"type\": \"box\", \"id\": \"plain\", \"width\": 8, \"height\": 8, \"at\": {\"x\": \"{i * 30}\", \"y\": 50}}]},"
      "{\"type\":\"repeat\",\"count\":3,\"children\":["
        "{\"type\": \"box\", \"id\": \"step\", \"width\": 8, \"height\": 8, \"at\": {\"x\": \"{i * 30%}\", \"y\": 50}}]},"
      "{\"type\": \"box\", \"id\": \"fifty\", \"width\": 8, \"height\": 8, \"at\": {\"x\": \"{50%}\", \"y\": 50}},"
      "{\"type\": \"box\", \"id\": \"mm\", \"width\": 8, \"height\": 8, \"at\": {\"x\": \"{10mm}\", \"y\": 50}},"
      "{\"type\": \"box\", \"id\": \"wide\", \"width\": 8, \"height\": 8, \"at\": {\"x\": \"{40000%}\", \"y\": 50}},"
      "{\"type\": \"box\", \"id\": \"down\", \"width\": 8, \"height\": 8, \"at\": [50, \"{20%}\"]},"
      "{\"type\": \"box\", \"id\": \"ring\", \"width\": 8, \"height\": 8, \"at\": {\"radius\": \"{30%}\", \"angle\": 90}},"
      "{\"type\": \"box\", \"id\": \"state\", \"width\": 8, \"height\": 8, \"at\": {\"x\": \"{v + 10%}\", \"y\": 50}}]}}";

static void a_unit_in_an_at_coordinate_is_refused_and_counted(void)
{
    static const placed_t want[] = {
        { "plain_0", -500, 0 }, { "plain_1", -200, 0 }, { "plain_2", 100, 0 },   /* i * 30 percent of 1000 px, from the centre */
        { "step_0", -500, 0 }, { "step_1", -500, 0 }, { "step_2", -500, 0 },     /* i * 30% reads 0, not 0.3 % */
        { "fifty", -500, 0 }, { "mm", -500, 0 }, { "wide", -500, 0 }, { "down", 0, -500 },   /* wide: a literal past 2^15 is two slots */
        { "ring", 0, 0 },                                                        /* radius 0 is the centre */
        { "state", -500, 0 },
    };
    lumilang_report_t report;
    world();
    unsigned before = lumilang_guard().units_refused;
    rig_load(DOC_AT_UNITS, "{\"v\":20}", &report);
    offsets_match(want, sizeof want / sizeof want[0], 1000);
    start("each refused coordinate is counted once at build");
    if (lumilang_guard().units_refused - before != 9) broke("counted %u, want 9", lumilang_guard().units_refused - before);
    else passed();
    rig_load(DOC_AT_UNITS, "{\"v\":60}", &report);
    int32_t x = 1, y = 1;
    start("and a refused coordinate stays put when the state it names changes");
    if (!rig_offset("state", &x, &y) || x != -500 || y != 0) broke("offset (%d,%d), want (-500,0)", (int) x, (int) y);
    else passed();
}

/* A state value of another kind than the place that reads it reads that place's default, counted in `kinds_refused`,
 * where it once read 0 and said nothing; one site per row, the state holding "hello" (a number for an image's name).
 * @req UI-142 */
#define KIND_BOX(inner) "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":[" inner "]}}"
/* An instance `s1` of a component whose body is `body`, passing `pass` to its params `params`. */
#define KIND_STRIP(params, pass, body) "{\"lumilang\":1,\"components\":{\"strip\":{\"params\":" params ",\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":[" body "]}}}," \
    "\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":[{\"type\":\"strip\",\"id\":\"s1\"" pass "}]}}"
#define KIND_READ_X "{\"type\": \"box\", \"id\": \"it\", \"width\": \"{x * 2}\", \"height\": 8}"
enum { KIND_WIDTH, KIND_HEIGHT, KIND_FLAG, KIND_PICK, KIND_BAR, KIND_TOGGLE, KIND_ROTATION, KIND_AT, KIND_EXPRESSION, KIND_EXPRESSION_TWICE, KIND_REPEAT, KIND_LINE, KIND_BOOLEAN, KIND_NULL, KIND_IMAGE, KIND_ABSENT, KIND_NUMBERS, KIND_IMAGE_ABSENT, KIND_OBJECT,
       KIND_PARAMETER_STRING, KIND_PARAMETER_BOOLEAN, KIND_PARAMETER_OBJECT, KIND_PARAMETER_NESTED, KIND_PARAMETER_DEFAULT, KIND_PARAMETER_NUMBER, KIND_PARAMETER_BINDING, KIND_PARAMETER_ABSENT };
static const struct { const char *site, *doc, *state; unsigned counted; } KIND_SITES[] = {
    [KIND_WIDTH] = { "a width", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": \"{k}\", \"height\": 8}"), "{\"k\":\"hello\"}", 1 },
    [KIND_HEIGHT] = { "a height", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": 8, \"height\": \"{k}\"}"), "{\"k\":\"hello\"}", 1 },
    [KIND_FLAG] = { "a flag", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": 8, \"height\": 8, \"hidden\": \"{k}\"}"), "{\"k\":\"hello\"}", 1 },
    [KIND_PICK] = { "a pick's condition", KIND_BOX("{\"type\": \"label\", \"id\": \"it\", \"text\": \"{k ? 'on' : 'off'}\"}"), "{\"k\":\"hello\"}", 0 },   /* a text is true when not empty (FMT-29): no number refused */
    [KIND_BAR] = { "a bar's value", KIND_BOX("{\"type\":\"bar\",\"id\":\"it\",\"width\":100,\"height\":10,\"value\":{\"$\":\"k\",\"min\":0,\"max\":100}}"), "{\"k\":\"hello\"}", 1 },
    [KIND_TOGGLE] = { "a toggle's value", KIND_BOX("{\"type\":\"toggle\",\"id\":\"it\",\"value\":{\"$\":\"k\"}}"), "{\"k\":\"hello\"}", 1 },
    [KIND_ROTATION] = { "a rotation", KIND_BOX("{\"type\": \"polygon\", \"id\": \"it\", \"width\": 8, \"height\": 8, \"points\": [[10, 10], [90, 10], [90, 50]], \"rotate\": \"{k}\"}"), "{\"k\":\"hello\"}", 1 },
    [KIND_AT] = { "an at coordinate", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": 8, \"height\": 8, \"at\": {\"x\": \"{k}\", \"y\": 50}}"), "{\"k\":\"hello\"}", 1 },
    [KIND_EXPRESSION] = { "an expression's name", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": \"{k * 2}\", \"height\": 8}"), "{\"k\":\"hello\"}", 1 },
    [KIND_EXPRESSION_TWICE] = { "an expression's name read again", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": \"{k * 2}\", \"height\": \"{k * 2}\"}"), "{\"k\":\"hello\"}", 2 },
    [KIND_REPEAT] = { "an expression's name read in each copy of a repeat", KIND_BOX("{\"type\": \"repeat\", \"count\": 3, \"children\": [{\"type\": \"box\", \"id\": \"it\", \"width\": \"{k * i}\", \"height\": 8}]}"), "{\"k\":\"hello\"}", 3 },
    [KIND_LINE] = { "a key three of a line's points read", KIND_BOX("{\"type\": \"line\", \"id\": \"it\", \"width\": 100, \"height\": 100, \"points\": [[\"{k}\", 0], [\"{k}\", 100], [\"{k + 10}\", 50]]}"), "{\"k\":\"hello\"}", 1 },   /* a line reads a key once (UI-84) */
    [KIND_BOOLEAN] = { "a boolean", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": \"{k}\", \"height\": 8}"), "{\"k\":true}", 1 },
    [KIND_NULL] = { "a null", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": \"{k}\", \"height\": 8}"), "{\"k\":null}", 1 },
    [KIND_IMAGE] = { "an image's name", KIND_BOX("{\"type\":\"image\",\"id\":\"it\",\"width\":8,\"height\":8,\"src\":{\"$\":\"k\"},\"alt\":\"x\"}"), "{\"k\":7}", 1 },
    [KIND_ABSENT] = { "a key the state does not hold", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": \"{nokey}\", \"height\": 8}"), "{\"k\":\"hello\"}", 0 },
    [KIND_NUMBERS] = { "numbers where numbers are read", KIND_BOX("{\"type\": \"box\", \"id\": \"it\", \"width\": \"{k}\", \"height\": \"{k + 1}\", \"hidden\": \"{k == 0}\"}"), "{\"k\":9}", 0 },
    [KIND_IMAGE_ABSENT] = { "an image's key the state does not hold", KIND_BOX("{\"type\":\"image\",\"id\":\"it\",\"width\":8,\"height\":8,\"src\":{\"$\":\"nokey\"},\"alt\":\"x\"}"), "{\"k\":7}", 0 },
    [KIND_OBJECT] = { "a picture bound to an object", KIND_BOX("{\"type\":\"image\",\"id\":\"it\",\"width\":8,\"height\":8,\"src\":{\"$\":\"k\"},\"alt\":\"x\"}"), "{\"k\":{}}", 0 },
    [KIND_PARAMETER_STRING] = { "a string a parameter hands an expression", KIND_STRIP("{\"x\":0}", ",\"x\":\"abc\"", KIND_READ_X), "{}", 1 },
    [KIND_PARAMETER_BOOLEAN] = { "a boolean a parameter hands an expression", KIND_STRIP("{\"x\":0}", ",\"x\":true", KIND_READ_X), "{}", 1 },
    [KIND_PARAMETER_OBJECT] = { "an object a parameter hands an expression", KIND_STRIP("{\"x\":0}", ",\"x\":{\"foo\":1}", KIND_READ_X), "{}", 1 },
    [KIND_PARAMETER_NESTED] = { "a string passed on through a second component", "{\"lumilang\":1,\"components\":{\"inner\":{\"params\":{\"x\":0},\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":[" KIND_READ_X "]}},"
        "\"strip\":{\"params\":{\"b\":0},\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":[{\"type\":\"inner\",\"id\":\"n1\",\"x\":{\"param\":\"b\"}}]}}},"
        "\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":[{\"type\":\"strip\",\"id\":\"s1\",\"b\":\"abc\"}]}}", "{}", 1 },
    [KIND_PARAMETER_DEFAULT] = { "a default string an expression reads", KIND_STRIP("{\"x\":\"abc\"}", "", KIND_READ_X), "{}", 1 },
    [KIND_PARAMETER_NUMBER] = { "a number a parameter hands an expression", KIND_STRIP("{\"x\":0}", ",\"x\":3", KIND_READ_X), "{}", 0 },
    [KIND_PARAMETER_ABSENT] = { "a required parameter nothing passed, which reads null", KIND_STRIP("{\"x\":null}", "", KIND_READ_X), "{}", 1 },
    [KIND_PARAMETER_BINDING] = { "a state number a parameter hands an expression", KIND_STRIP("{\"x\":0}", ",\"x\":\"{k}\"", KIND_READ_X), "{\"k\":4}", 0 },
};

static void a_state_value_of_another_kind_is_counted_where_it_is_read(void)
{
    for (unsigned row = 0; row < sizeof KIND_SITES / sizeof KIND_SITES[0]; row++) {
        lumilang_report_t report;
        world();
        if (row == KIND_IMAGE && !getenv("LUMILANG_WAITING")) {
            printf("  WAIT  an image's name bound to a number is counted (a records gap, display-fleet#4178); LUMILANG_WAITING=1 runs it\n");
            continue;
        }
        unsigned before = lumilang_guard().kinds_refused;
        rig_load(KIND_SITES[row].doc, KIND_SITES[row].state, &report);
        unsigned counted = lumilang_guard().kinds_refused - before;
        char what[96];
        snprintf(what, sizeof what, "%s is counted %u time(s) at build", KIND_SITES[row].site, KIND_SITES[row].counted);
        start(what);
        if (counted != KIND_SITES[row].counted) broke("counted %u", counted);
        else passed();
    }
}

/* One site's document rendered with `state`; its node is `it`. */
static void kind_load(unsigned site, const char *state)
{
    lumilang_report_t report;
    rig_load(KIND_SITES[site].doc, state, &report);
}

static void a_state_value_of_another_kind_reads_the_default_of_its_place(void)
{
    world();
    kind_load(KIND_WIDTH, KIND_SITES[KIND_WIDTH].state);
    start("a width bound to a string is 0 wide");
    if (rig_width("it") != 0) broke("%d px wide", (int) rig_width("it"));
    else passed();
    kind_load(KIND_FLAG, KIND_SITES[KIND_FLAG].state);
    start("a flag bound to a string stays off");
    if (!shown("it")) broke("hidden");
    else passed();
    kind_load(KIND_BAR, KIND_SITES[KIND_BAR].state);
    start("a bar bound to a string stands at its minimum");
    if (rig_bar("it", 0, 100) != 0) broke("value %d", (int) rig_bar("it", 0, 100));
    else passed();
    kind_load(KIND_AT, KIND_SITES[KIND_AT].state);
    int32_t x = 1, y = 1;
    start("an at coordinate bound to a string is 0 percent");
    if (!rig_offset("it", &x, &y) || x != -500 || y != 0) broke("offset (%d,%d)", (int) x, (int) y);
    else passed();
}

static void a_patch_that_brings_the_wrong_kind_is_counted_too(void)
{
    world();
    kind_load(KIND_WIDTH, "{\"k\":40}");
    unsigned before = lumilang_guard().kinds_refused;
    kind_load(KIND_WIDTH, KIND_SITES[KIND_WIDTH].state);
    start("a width patched from a number to a string is counted and reads 0");
    if (lumilang_guard().kinds_refused - before != 1) broke("counted %u", lumilang_guard().kinds_refused - before);
    else if (rig_width("it") != 0) broke("%d px wide", (int) rig_width("it"));
    else passed();
    kind_load(KIND_TOGGLE, "{\"k\":1}");
    before = lumilang_guard().kinds_refused;
    kind_load(KIND_TOGGLE, KIND_SITES[KIND_TOGGLE].state);
    start("and a toggle patched from a number to a string");
    if (lumilang_guard().kinds_refused - before != 1) broke("counted %u", lumilang_guard().kinds_refused - before);
    else passed();
}

/* `lamp_0`'s instance is on and `lamp_1`'s off. */
static const char *DOC_REPEAT_WHILE =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"repeat\",\"count\":2,\"binding\":{\"on\":{\"$\":\"levels\"}},\"children\":["
      "{\"type\":\"box\",\"id\":\"lamp\",\"width\":40,\"height\":40,"
       "\"while\":[{\"state\":\"{on}\",\"background-color\":\"danger\"}]}]}]}}";
#define LAMPS_STATE "{\"levels\":[1,0]}"

/* The pixel at the centre of the shown record `id`; 0 when none is shown. */
static uint16_t centre_pixel(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) ? rig_pixel((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2) : 0;
}

static void lamps_differ(const char *what)
{
    start(what);
    if (!shown("lamp_0") || !shown("lamp_1")) broke("the lamps are not shown");
    else if (centre_pixel("lamp_0") == centre_pixel("lamp_1")) broke("both lamps are %04x", centre_pixel("lamp_0"));
    else passed();
}

/* A read in the screen before's document finds no such binding, or leaves its memory: only ASan sees that, in fuzz_doc. */
static void a_while_reads_its_repeat_binding_in_its_own_document(void)
{
    lumilang_report_t report;
    world();
    rig_load(DOC_OTHER, "{}", &report);
    rig_load(DOC_REPEAT_WHILE, LAMPS_STATE, &report);
    lamps_differ("a `while` naming a repeat binding holds from the build, after another screen");

    world();
    rig_load(DOC_OTHER, "{}", &report);
    rig_sheet_load(DOC_REPEAT_WHILE, LAMPS_STATE, &report);
    rig_run(rig_now() + 5);
    lamps_differ("and in a sheet over another screen");
}

int main(void)
{
    printf("UI-51 - a `repeat` node expands its children N times in place\n\n");

    a_repeat_builds_n_instances_with_numbered_ids_and_per_instance_height();
    a_repeat_stays_on_the_fast_patch_path();
    a_repeat_instance_patches_independently_of_its_siblings();
    a_repeat_document_tears_down_cleanly_when_swapped_for_another();
    window_blinds_nine_slats_full_lifecycle();
    a_repeat_binding_name_in_h_survives_a_patch();
    a_repeat_binding_supplies_each_instance_s_text();
    a_repeat_binding_supplies_each_instance_s_tap_verb();
    a_repeat_of_two_children_builds_pairs_in_place();
    at_places_a_widget_from_its_box_centre();
    at_follows_its_box_when_resized();
    a_written_at_rounds_exactly();
    a_unit_in_an_at_coordinate_is_refused_and_counted();
    a_state_value_of_another_kind_is_counted_where_it_is_read();
    a_state_value_of_another_kind_reads_the_default_of_its_place();
    a_patch_that_brings_the_wrong_kind_is_counted_too();
    a_while_reads_its_repeat_binding_in_its_own_document();

    printf("\nUI-51: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
