/*
 * UI-51 — a `repeat` node expands its children N times in place; `at`
 * places a widget at a position of its box.
 *
 *     python3 panel/test/test_lumilang_repeat.py
 *
 * Proves: instance count, order, ids and per-instance `height` at build, no
 * widget for the repeat itself; the fast PATCH path per instance; `at`'s
 * offset from the box centre, polar and cartesian alike; a string binding's
 * per-instance text and tap verb. Harness shared
 * with test_lumilang_dev3.c via lumilang_test_util.h.
 */
#include "lumilang_test_util.h"

#define POOL_TOTAL LVMOCK_POOL_TOTAL

/* Three instances, one template: each slat's own `height` is `i == sel ? 80 :
 * 20` - a per-instance expr whose result depends on BOTH `i` (bound by
 * `repeat`) and `sel` (a named state binding), so the same document proves
 * both halves of UI-51's accepts at once. */
static const char *DOC_REPEAT =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"children\":["
      "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,"
      "\"height\":{\"expr\":\"i == sel ? 80 : 20\"}}]}]}}";
#define S_SEL0 "{\"sel\":0}"
/* Same `sel`, a state key the expr never reads changed - the "unrelated
 * change does not move them" half. */
#define S_SEL0_NOISE "{\"sel\":0,\"noise\":1}"
/* No instance matches `sel` - every slat falls to 20. */
#define S_SEL_NONE "{\"sel\":9}"
#define S_SEL2 "{\"sel\":2}"

/* The three slats' own heights, read off the glass by id - every check
 * below asks the same question of a different render. */
static void slat_heights(lv_obj_t *scr, int32_t *h0, int32_t *h1, int32_t *h2)
{
    *h0 = lv_obj_get_height(by_id(scr, "slat_0"));
    *h1 = lv_obj_get_height(by_id(scr, "slat_1"));
    *h2 = lv_obj_get_height(by_id(scr, "slat_2"));
}

static void a_repeat_builds_n_instances_with_numbered_ids_and_per_instance_height(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_REPEAT, S_SEL0, &rep);
    lv_obj_t *scr = lv_screen_active();

    lv_obj_t *s0 = by_id(scr, "slat_0");
    lv_obj_t *s1 = by_id(scr, "slat_1");
    lv_obj_t *s2 = by_id(scr, "slat_2");

    start("a `repeat` block builds `count` instances with `<id>_<n>` ids");
    if (!s0 || !s1 || !s2) {
        broke("expected slat_0/slat_1/slat_2 on the glass; got %p/%p/%p",
              (void *) s0, (void *) s1, (void *) s2);
    } else {
        passed();
    }
    if (!s0 || !s1 || !s2) return;

    start("and no fourth instance, no shared 'slat' id left on the template");
    if (by_id(scr, "slat_3") || by_id(scr, "slat")) {
        broke("found an instance this document's `count`:3 should not have "
              "produced");
    } else {
        passed();
    }

    start("each instance's own `h`-expr resolves against its OWN `i`");
    int32_t h0, h1, h2;
    slat_heights(scr, &h0, &h1, &h2);
    if (h0 != 80 || h1 != 20 || h2 != 20) {
        broke("sel=0 should give heights 80/20/20 for i=0/1/2; got %d/%d/%d",
              (int) h0, (int) h1, (int) h2);
    } else {
        passed();
    }
}

static void a_repeat_stays_on_the_fast_patch_path(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_REPEAT, S_SEL0, &rep);

    render_t r = render(DOC_REPEAT, S_SEL0_NOISE, &rep);

    start("a `repeat` document does not rebuild on an unrelated state change");
    if (rebuilt(&r)) {
        broke("a state key the expr never reads moved and the tree rebuilt "
              "anyway: %d widget(s) built, screen #%d -> #%d. Unlike `each`, "
              "`repeat` stays on the fast path.",
              r.created, r.screen_before, r.screen_after);
    } else {
        passed();
    }

    start("and the heights this noise does not touch stay put");
    lv_obj_t *scr = lv_screen_active();
    int32_t h0, h1, h2;
    slat_heights(scr, &h0, &h1, &h2);
    if (h0 != 80 || h1 != 20 || h2 != 20) {
        broke("an unrelated state change moved the heights: %d/%d/%d, want "
              "80/20/20", (int) h0, (int) h1, (int) h2);
    } else {
        passed();
    }
}

/* The correctness half: moving which instance `sel` selects must patch
 * ONLY the instances whose own resolved value actually changed - proof
 * that patch_one() (lumilang.c) reads each entry's OWN packed i/total
 * (lumip_repeat_unpack(), lumilang_prop.inc) rather than one shared value. */
static void a_repeat_instance_patches_independently_of_its_siblings(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_REPEAT, S_SEL0, &rep);   /* 80/20/20 */

    render_t r1 = render(DOC_REPEAT, S_SEL_NONE, &rep);   /* -> 20/20/20 */
    lv_obj_t *scr = lv_screen_active();

    start("moving `sel` off instance 0 does not rebuild, and patches only it");
    int32_t h0, h1, h2;
    slat_heights(scr, &h0, &h1, &h2);
    if (rebuilt(&r1)) {
        broke("a `repeat` instance's own bound `h` rebuilt the tree instead "
              "of patching: %d widget(s) built.", r1.created);
    } else if (h0 != 20 || h1 != 20 || h2 != 20) {
        broke("sel=9 (no match) should give 20/20/20; got %d/%d/%d",
              (int) h0, (int) h1, (int) h2);
    } else {
        passed();
    }

    render_t r2 = render(DOC_REPEAT, S_SEL2, &rep);       /* -> 20/20/80 */

    start("moving `sel` onto instance 2 moves only instance 2");
    h0 = lv_obj_get_height(by_id(scr, "slat_0"));
    h1 = lv_obj_get_height(by_id(scr, "slat_1"));
    h2 = lv_obj_get_height(by_id(scr, "slat_2"));
    if (rebuilt(&r2)) {
        broke("patching `sel` onto a different instance rebuilt the tree.");
    } else if (h0 != 20 || h1 != 20 || h2 != 80) {
        broke("sel=2 should give 20/20/80 (instance 0 must NOT have moved "
              "again, instance 1 must still not have moved); got %d/%d/%d",
              (int) h0, (int) h1, (int) h2);
    } else {
        passed();
    }
}

/* A `repeat` block's own teardown: swapping to an unrelated document tears
 * down all `count` instances the same way any other rebuild does, and
 * swapping back rebuilds them cleanly a second time. Exercised under
 * valgrind (panel/test/test_lumilang_repeat.py's own header) to prove the
 * per-instance widgets and their lumip_entry_t slots do not outlive the
 * screen that held them - the "teardown, document swap" half of UI-51's
 * own lifecycle requirement, alongside the build/patch checks above. */
static const char *DOC_OTHER =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"solo\",\"text\":\"elsewhere\"}]}}";

static void a_repeat_document_tears_down_cleanly_when_swapped_for_another(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_REPEAT, S_SEL0, &rep);

    render_t r = render(DOC_OTHER, "{}", &rep);
    lv_obj_t *scr = lv_screen_active();

    start("swapping away from a `repeat` document tears down its instances");
    if (!rebuilt(&r)) {
        broke("a completely different document did not rebuild the tree");
    } else if (by_id(scr, "slat_0") || by_id(scr, "slat_1") || by_id(scr, "slat_2")) {
        broke("a repeat instance survived a document swap that dropped it");
    } else if (!by_id(scr, "solo")) {
        broke("the new document's own widget is missing after the swap");
    } else {
        passed();
    }

    render_t r2 = render(DOC_REPEAT, S_SEL0, &rep);
    start("and swapping back rebuilds a fresh set of instances");
    scr = lv_screen_active();
    if (!rebuilt(&r2) || !by_id(scr, "slat_0") || !by_id(scr, "slat_2")) {
        broke("swapping back to the `repeat` document did not rebuild it");
    } else {
        passed();
    }
}

/* The real caller (issue #787, lumilang/examples/window-blinds/): its ACTUAL
 * template - a column per slat, stacked in a `box`, a spacer at top_expr()
 * above the slat - at the real `count` (9). Exercised under valgrind the
 * same way as the synthetic cases above (`python3 test_lumilang_repeat.py
 * --keep`, then `valgrind ./test_lumilang_repeat`) - build, patch, teardown,
 * swap. Expected spacer heights - y(i), slat i's top edge - are computed
 * independently in Python and pinned here as plain numbers; each slat is
 * the rail minus its own. */
static const char *DOC_WINDOW_BLINDS =
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"children\":["
    "{\"type\":\"repeat\",\"count\":9,\"children\":["
    "{\"type\":\"col\",\"width\":40,\"height\":\"fill\","
      "\"gap\":0,\"children\":["
      "{\"type\":\"box\",\"id\":\"top\",\"height\":{\"expr\":\"max(max(0, "
        "i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch)\"}},"
      "{\"type\":\"box\",\"id\":\"slat\",\"height\":{\"expr\":\"max(edge0+9*pitch, 10) - round("
        "max(max(0, i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch))\"}}]}]}]}}";
#define S_WB_A "{\"edge0\":-20,\"pitch\":10}"   /* rail 70 */
#define S_WB_B "{\"edge0\":-60,\"pitch\":10}"   /* rail 30: squeezed */

/* y(i) on every spacer, and `bottom - y(i)` on the slat under it. */
static int wb_tops_match(lv_obj_t *scr, const int32_t *want, int32_t bottom)
{
    for (int i = 0; i < 9; i++) {
        char top[8], slat[8];
        snprintf(top, sizeof(top), "top_%d", i);
        snprintf(slat, sizeof(slat), "slat_%d", i);
        lv_obj_t *t = by_id(scr, top), *s = by_id(scr, slat);
        if (!t || !s) {
            broke("instance %d is missing from the glass", i);
            return 0;
        }
        if (lv_obj_get_height(t) != want[i] ||
            lv_obj_get_height(s) != bottom - want[i]) {
            broke("instance %d: top %d slat %d, want %d and %d", i,
                  (int) lv_obj_get_height(t), (int) lv_obj_get_height(s),
                  (int) want[i], (int) (bottom - want[i]));
            return 0;
        }
    }
    return 1;
}

static void window_blinds_nine_slats_full_lifecycle(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_WINDOW_BLINDS, S_WB_A, &rep);
    lv_obj_t *scr = lv_screen_active();

    static const int32_t want_a[9] = { 0, 0, 0, 10, 20, 30, 40, 50, 60 };
    start("the real window-blinds h-expr builds all 9 slats correctly");
    if (wb_tops_match(scr, want_a, 70)) passed();

    render_t r = render(DOC_WINDOW_BLINDS, S_WB_B, &rep);
    scr = lv_screen_active();
    static const int32_t want_b[9] = { 0, 0, 0, 0, 0, 0, 4, 10, 20 };
    start("a drop/tilt-equivalent state change (edge0/pitch) patches all 9 "
          "without a rebuild");
    if (rebuilt(&r)) {
        broke("edge0/pitch moved and the tree rebuilt: %d widget(s) built",
              r.created);
    } else if (wb_tops_match(scr, want_b, 30)) {
        passed();
    }

    render_t r2 = render(DOC_OTHER, "{}", &rep);
    scr = lv_screen_active();
    start("swapping away from window-blinds tears down all 9 instances");
    int leaked = 0;
    for (int i = 0; i < 9 && !leaked; i++) {
        char id[8];
        snprintf(id, sizeof(id), "slat_%d", i);
        leaked = by_id(scr, id) != NULL;
    }
    if (!rebuilt(&r2)) {
        broke("a completely different document did not rebuild the tree");
    } else if (leaked) {
        broke("a repeat instance survived a document swap that dropped it");
    } else if (!by_id(scr, "solo")) {
        broke("the new document's own widget is missing after the swap");
    } else {
        passed();
    }
}

/* A `height`-expr reading a repeat's `binding` name keeps reading this
 * instance's slot on a patch, not the top-level state. @req UI-49 */
static const char *DOC_REPEAT_BINDING =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"binding\":{\"lv\":{\"$\":\"levels\"}},"
      "\"children\":[{\"type\":\"box\",\"id\":\"slat\",\"width\":40,\"height\":{\"expr\":\"lv * 2\"}}]}]}}";

static void a_repeat_binding_name_in_h_survives_a_patch(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_REPEAT_BINDING, "{\"levels\":[10,20,30],\"noise\":0}", &rep);
    render_t r = render(DOC_REPEAT_BINDING, "{\"levels\":[15,20,30],\"noise\":1}", &rep);
    lv_obj_t *scr = lv_screen_active();
    int32_t h0, h1, h2;
    slat_heights(scr, &h0, &h1, &h2);
    start("an h-expr reads its instance's binding slot on a patch too");
    if (rebuilt(&r)) {
        broke("a levels change rebuilt the tree instead of patching");
    } else if (h0 != 30 || h1 != 40 || h2 != 60) {
        broke("levels 15/20/30 should give 30/40/60; got %d/%d/%d",
              (int) h0, (int) h1, (int) h2);
    } else {
        passed();
    }
}

/* String arrays through repeat.binding: each label reads its own slot, and a
 * hidden bound to a binding re-resolves in its instance on a patch. */
static const char *DOC_LABELS =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"binding\":{\"name\":{\"$\":\"labels\"},"
      "\"off\":{\"$\":\"offs\"}},\"children\":["
      "{\"type\":\"label\",\"id\":\"lbl\",\"text\":{\"$\":\"name\"},"
      "\"hidden\":{\"$\":\"off\"}}]}]}}";

static const char *text_of(lv_obj_t *scr, const char *id)
{
    lv_obj_t *o = by_id(scr, id);
    return o ? lv_label_get_text(o) : "(absent)";
}

static void a_repeat_binding_supplies_each_instance_s_text(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_LABELS, "{\"labels\":[\"a\",\"b\",\"c\"],\"offs\":[1,0,0]}", &rep);
    lv_obj_t *scr = lv_screen_active();
    start("a string array in repeat.binding labels each instance from its own slot");
    if (strcmp(text_of(scr, "lbl_1"), "b") || strcmp(text_of(scr, "lbl_2"), "c")) {
        broke("lbl_1/lbl_2 read '%s'/'%s', want 'b'/'c'",
              text_of(scr, "lbl_1"), text_of(scr, "lbl_2"));
    } else {
        passed();
    }
    render_t r = render(DOC_LABELS, "{\"labels\":[\"a\",\"x\",\"c\"],\"offs\":[1,0,0]}", &rep);
    scr = lv_screen_active();
    start("a changed label array patches only its instance, the bound hidden read in scope");
    if (rebuilt(&r)) {
        broke("a labels change rebuilt the tree: %d widget(s) built", r.created);
    } else if (strcmp(text_of(scr, "lbl_1"), "x") || strcmp(text_of(scr, "lbl_2"), "c")) {
        broke("lbl_1/lbl_2 read '%s'/'%s' after the patch, want 'x'/'c'",
              text_of(scr, "lbl_1"), text_of(scr, "lbl_2"));
    } else {
        passed();
    }
}

/* A verb per instance: the watch-launcher's shape, one template emitting eight verbs. */
static const char *DOC_VERBS =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"width\":\"fill\",\"height\":\"fill\",\"children\":["
    "{\"type\":\"repeat\",\"count\":3,\"binding\":{\"verb\":{\"$\":\"verbs\"}},\"children\":["
      "{\"type\":\"button\",\"id\":\"app\",\"text\":\"go\",\"width\":20,\"height\":20,"
      "\"at\":{\"radius\":40,\"angle\":{\"expr\":\"i*360/total\"}},"
      "\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}}}}]}]}]}}";

/* The verb instance `k` taps, or "(nothing)". */
static const char *app_verb(int k)
{
    char id[8];
    snprintf(id, sizeof id, "app_%d", k);
    const char *tap = NULL, *chg = NULL;
    lv_obj_t *o = by_id(lv_screen_active(), id);
    if (o) lumilang_node_verbs(o, &tap, &chg);
    return tap ? tap : "(nothing)";
}

#define S_VERBS "{\"verbs\":[\"open.mail\",\"open.maps\",\"open.music\"]}"

static void a_repeat_binding_supplies_each_instance_s_tap_verb(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_VERBS, S_VERBS, &rep);
    start("each instance's tap emits its own slot of the verb array");
    if (strcmp(app_verb(0), "open.mail") || strcmp(app_verb(2), "open.music"))
        broke("app_0/app_2 tap '%s'/'%s'", app_verb(0), app_verb(2));
    else
        passed();

    render_t r = render(DOC_VERBS, S_VERBS, &rep);
    start("the identical state again builds nothing, though a bound verb cannot patch");
    if (rebuilt(&r)) broke("re-sending the same state rebuilt the tree: %d widget(s) built", r.created);
    else passed();

    r = render(DOC_VERBS, "{\"verbs\":[\"open.mail\",\"open.maps\",\"open.news\"]}", &rep);
    start("and a changed verb array rebuilds, app_2 now emitting its new verb");
    if (!rebuilt(&r) || strcmp(app_verb(2), "open.news"))
        broke("rebuilt=%d, app_2 taps '%s'", rebuilt(&r), app_verb(2));
    else
        passed();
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
    render(DOC_PAIRS, "{}", &rep);
    lv_obj_t *host = by_id(lv_screen_active(), "host");
    static const char *want[4] = { "a_0", "b_0", "a_1", "b_1" };
    start("a repeat of two children puts count pairs, in order, in its parent");
    if (!host || lv_obj_get_child_count(host) != 4) {
        broke("the column holds %d children, want 4 (and none for the repeat)",
              host ? (int) lv_obj_get_child_count(host) : -1);
        return;
    }
    for (int k = 0; k < 4; k++) {
        const char *id = lumilang_obj_id(lv_obj_get_child(host, k));
        if (!id || strcmp(id, want[k])) {
            broke("child %d is '%s', want '%s'", k, id ? id : "(none)", want[k]);
            return;
        }
    }
    passed();
}

/* `at`: polar and cartesian name the same point; the offset is from the
 * content centre, inside the box's padding; a row does not place it. */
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
    render(DOC_AT, "{}", &rep);
    lv_obj_t *scr = lv_screen_active();
    int32_t px = -1, py = -1, cx = -1, cy = -1, rx, ry;
    bool polar = lvmock_align_of(by_id(scr, "polar"), &px, &py);
    bool xy = lvmock_align_of(by_id(scr, "xy"), &cx, &cy);
    start("`at` {radius 40, angle 90} and [50, 90] sit 40% of the content below its centre");
    if (!polar || !xy || px != 0 || py != 40 || cx != 0 || cy != 40) {
        broke("offsets (%d,%d) and (%d,%d), want (0,40) for both in a 100 px content box",
              (int) px, (int) py, (int) cx, (int) cy);
    } else {
        passed();
    }
    start("and inside a row it is not placed, and is reported");
    if (lvmock_align_of(by_id(scr, "inrow"), &rx, &ry) || rep.ignored_props == 0) {
        broke("a row child with `at` was aligned, or nothing was reported");
    } else {
        passed();
    }
}

/* `at` follows its box: placed again when the box's size changes, once per
 * change, and not when a layout finds the size unchanged. @req UI-51 */
static void at_follows_its_box_when_resized(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_AT, "{}", &rep);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_t *xy = by_id(scr, "xy");
    lv_obj_set_size(lv_obj_get_parent(xy), 220, 220);
    uint32_t before = lumilang_layout_debug_count();
    lv_obj_update_layout(scr);
    int32_t x = -1, y = -1;
    lvmock_align_of(xy, &x, &y);
    start("a resized box moves its `at` child: [50, 90] is 40% of the new 200 px content");
    if (x != 0 || y != 80 || lumilang_layout_debug_count() - before != 1) {
        broke("offset (%d,%d) after %u placement(s), want (0,80) after 1",
              (int) x, (int) y, (unsigned) (lumilang_layout_debug_count() - before));
    } else {
        passed();
    }
    lv_obj_update_layout(scr);
    start("and a layout that finds the size unchanged places nothing");
    if (lumilang_layout_debug_count() - before != 1) broke("placed again at the same size");
    else passed();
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
    render(DOC_AT_WRITTEN, "{}", &rep);
    lv_obj_t *scr = lv_screen_active();
    static const struct { const char *id; int32_t x, y; } want[] = {
        { "half", -644, 644 }, { "held", -688, 688 }, { "exponent", 0, 0 }, { "whole", -688, 688 },
    };
    for (unsigned k = 0; k < sizeof want / sizeof want[0]; k++) {
        int32_t x = 1, y = 1;
        bool aligned = lvmock_align_of(by_id(scr, want[k].id), &x, &y);
        start(want[k].id);
        if (!aligned || x != want[k].x || y != want[k].y)
            broke("offset (%d,%d), want (%d,%d) in a 1375 px box", (int) x, (int) y, (int) want[k].x, (int) want[k].y);
        else passed();
    }
}

/* `at` is percent of the box, so a `%` or `mm` on a number in a coordinate is no unit there: the coordinate reads 0, counted,
 * where it once drew at 0.3 % and at the millimetres as percent. @req UI-139 */
static const char *DOC_AT_UNITS =
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":1000,\"height\":1000,\"padding\":0,\"children\":["
      "{\"type\":\"repeat\",\"count\":3,\"children\":["
        "{\"type\":\"box\",\"id\":\"plain\",\"width\":8,\"height\":8,\"at\":{\"x\":{\"expr\":\"i * 30\"},\"y\":50}}]},"
      "{\"type\":\"repeat\",\"count\":3,\"children\":["
        "{\"type\":\"box\",\"id\":\"step\",\"width\":8,\"height\":8,\"at\":{\"x\":{\"expr\":\"i * 30%\"},\"y\":50}}]},"
      "{\"type\":\"box\",\"id\":\"fifty\",\"width\":8,\"height\":8,\"at\":{\"x\":{\"expr\":\"50%\"},\"y\":50}},"
      "{\"type\":\"box\",\"id\":\"mm\",\"width\":8,\"height\":8,\"at\":{\"x\":{\"expr\":\"10mm\"},\"y\":50}},"
      "{\"type\":\"box\",\"id\":\"wide\",\"width\":8,\"height\":8,\"at\":{\"x\":{\"expr\":\"40000%\"},\"y\":50}},"
      "{\"type\":\"box\",\"id\":\"down\",\"width\":8,\"height\":8,\"at\":[50,{\"expr\":\"20%\"}]},"
      "{\"type\":\"box\",\"id\":\"ring\",\"width\":8,\"height\":8,\"at\":{\"radius\":{\"expr\":\"30%\"},\"angle\":90}},"
      "{\"type\":\"box\",\"id\":\"state\",\"width\":8,\"height\":8,\"at\":{\"x\":{\"expr\":\"v + 10%\"},\"y\":50}}]}}";

static void a_unit_in_an_at_coordinate_is_refused_and_counted(void)
{
    static const struct { const char *id; int32_t x, y; } want[] = {
        { "plain_0", -500, 0 }, { "plain_1", -200, 0 }, { "plain_2", 100, 0 },   /* i * 30 percent of 1000 px, from the centre */
        { "step_0", -500, 0 }, { "step_1", -500, 0 }, { "step_2", -500, 0 },     /* i * 30% reads 0, not 0.3 % */
        { "fifty", -500, 0 }, { "mm", -500, 0 }, { "wide", -500, 0 }, { "down", 0, -500 },   /* wide: a literal past 2^15 is two slots */
        { "ring", 0, 0 },                                                        /* radius 0 is the centre */
        { "state", -500, 0 },
    };
    lumilang_report_t report;
    world();
    unsigned before = lumilang_guard().units_refused;
    render(DOC_AT_UNITS, "{\"v\":20}", &report);
    lv_obj_t *screen = lv_screen_active();
    for (unsigned row = 0; row < sizeof want / sizeof want[0]; row++) {
        int32_t x = 1, y = 1;
        bool aligned = lvmock_align_of(by_id(screen, want[row].id), &x, &y);
        start(want[row].id);
        if (!aligned || x != want[row].x || y != want[row].y)
            broke("offset (%d,%d), want (%d,%d) in a 1000 px box", (int) x, (int) y, (int) want[row].x, (int) want[row].y);
        else passed();
    }
    start("each refused coordinate is counted once at build");
    if (lumilang_guard().units_refused - before != 9) broke("counted %u, want 9", lumilang_guard().units_refused - before);
    else passed();
    render(DOC_AT_UNITS, "{\"v\":60}", &report);
    int32_t x = 1, y = 1;
    start("and a refused coordinate stays put when the state it names changes");
    if (!lvmock_align_of(by_id(lv_screen_active(), "state"), &x, &y) || x != -500 || y != 0) broke("offset (%d,%d), want (-500,0)", (int) x, (int) y);
    else passed();
}

int main(void)
{
    lvmock_pool(POOL_TOTAL, 256);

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

    printf("\nUI-51: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
