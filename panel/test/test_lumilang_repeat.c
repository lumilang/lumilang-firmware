/*
 * UI-47 — N sibling nodes from one template, with per-item computed
 * properties.
 *
 *     python3 panel/test/test_lumilang_repeat.py
 *
 * `repeat` builds `count` instances of one node, each with its own `i`/
 * `total` bound into an expr-arm `h` (UI-41's expr arm, one level up).
 * Proves: right instance count/ids/heights at build; `repeat` stays on
 * the fast PATCH path (unlike `each`); a later state change re-evaluates
 * each instance INDEPENDENTLY. Harness shared with test_lumilang_dev3.c via
 * lumilang_test_util.h.
 */
#include "lumilang_test_util.h"

#define POOL_TOTAL LVMOCK_POOL_TOTAL

/* Three instances, one template: each slat's own `h` is `i == sel ? 80 :
 * 20` - a per-instance expr whose result depends on BOTH `i` (bound by
 * `repeat`) and `sel` (a named state binding), so the same document proves
 * both halves of UI-47's own accepts at once. */
static const char *DOC_REPEAT =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"box\",\"repeat\":{\"count\":3},\"id\":\"slat\",\"w\":40,"
      "\"h\":{\"expr\":\"i == sel ? 80 : 20\"}}]}}";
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
 * screen that held them - the "teardown, document swap" half of UI-47's
 * own lifecycle requirement, alongside the build/patch checks above. */
static const char *DOC_OTHER =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"label\",\"id\":\"solo\",\"text\":\"elsewhere\"}]}}";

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
    "{\"lumilang\":1,\"root\":{\"t\":\"box\",\"children\":["
    "{\"t\":\"col\",\"repeat\":{\"count\":9},\"w\":40,\"h\":\"fill\","
      "\"gap\":0,\"children\":["
      "{\"t\":\"box\",\"id\":\"top\",\"h\":{\"expr\":\"max(max(0, "
        "i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch)\"}},"
      "{\"t\":\"box\",\"id\":\"slat\",\"h\":{\"expr\":\"max(edge0+9*pitch, 10) - round("
        "max(max(0, i*4+(max(edge0+9*pitch, 10)-100)*26/90), edge0+i*pitch))\"}}]}]}}";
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

/* An `h`-expr reading a `repeat.binding` name keeps reading this
 * instance's slot on a patch, not the top-level state. @req UI-49 */
static const char *DOC_REPEAT_BINDING =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"box\",\"repeat\":{\"count\":3,\"binding\":{\"lv\":{\"$\":\"levels\"}}},"
      "\"id\":\"slat\",\"w\":40,\"h\":{\"expr\":\"lv * 2\"}}]}}";

static void a_repeat_binding_name_in_h_survives_a_patch(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_REPEAT_BINDING, "{\"levels\":[10,20,30],\"noise\":0}", &rep);
    render_t r = render(DOC_REPEAT_BINDING, "{\"levels\":[15,20,30],\"noise\":1}", &rep);
    lv_obj_t *scr = lv_screen_active();
    int32_t h0, h1, h2;
    slat_heights(scr, &h0, &h1, &h2);
    start("an h-expr reads its instance's repeat.binding slot on a patch too");
    if (rebuilt(&r)) {
        broke("a levels change rebuilt the tree instead of patching");
    } else if (h0 != 30 || h1 != 40 || h2 != 60) {
        broke("levels 15/20/30 should give 30/40/60; got %d/%d/%d",
              (int) h0, (int) h1, (int) h2);
    } else {
        passed();
    }
}

int main(void)
{
    lvmock_pool(POOL_TOTAL, 256);

    printf("UI-47 - a `repeat` block generates N sibling nodes from one "
           "template\n\n");

    a_repeat_builds_n_instances_with_numbered_ids_and_per_instance_height();
    a_repeat_stays_on_the_fast_patch_path();
    a_repeat_instance_patches_independently_of_its_siblings();
    a_repeat_document_tears_down_cleanly_when_swapped_for_another();
    window_blinds_nine_slats_full_lifecycle();
    a_repeat_binding_name_in_h_survives_a_patch();

    printf("\nUI-47: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
