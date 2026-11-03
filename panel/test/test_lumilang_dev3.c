/*
 * DEV-3, kept true: "updating a subject redraws only the widgets bound to it".
 * @req DEV-3
 *
 *     python3 panel/test/test_lumilang_dev3.py
 *
 * This suite exists because that acceptance line was FALSE for as long as
 * lumilang_load() has worked the way it did, and nothing went red. DEV-3 is
 * `status: done` and its only traced site was ui-client/, the reference
 * firmware; panel/ answered every named-state change by re-parsing the
 * document, deleting the screen and rebuilding every widget. `reqtrace check`
 * did not and cannot notice, because it verifies that a marker RESOLVES, not
 * that an `accepts` line is MET.
 *
 * So a requirement being implemented is not a requirement going away. This is
 * the check that keeps DEV-3 true: a later change that reintroduces a full
 * rebuild on a state change fails here, by name, with a sentence saying which
 * requirement it broke.
 *
 * What this is NOT
 *
 * It is not a performance test and it must not become one. There is no
 * instruction count, no timer and no budget in this file. A budget answers
 * "is it fast" and can stay green while the behaviour regresses subtly - a
 * patch path that quietly stopped patching one property kind, say - and a
 * behavioural assertion answers "is DEV-3 still true", which is the different
 * question this file is for. The instruction counts that say what it is worth
 * are host-tier, against real LVGL, in ~/research/lumilang-fastpath.md, and the
 * budget belongs to whoever owns that.
 *
 * Both directions, because one alone is worthless
 *
 * A suite that only asserted "a state change does not rebuild" would go green
 * on a renderer that patches nothing and shows a stale screen, which is worse
 * than the defect it replaced. So every case here asserts three things
 * together: whether the tree was rebuilt, whether the widgets bound to the
 * state are showing the new values, and - for a change that alters the tree's
 * SHAPE - that the renderer fell back to the full rebuild rather than patching
 * something it cannot patch.
 *
 * The fake LVGL (panel/test/lvmock/) is the right instrument for exactly this:
 * `lvmock_created()` answers "did this build any widgets" and the screen
 * object's serial answers "is this the same screen", which together are the
 * whole of what "redraws only the widgets bound to it" means at this tier.
 * lv_mock.h's header says what else it will and will not answer.
 */
/* start()/broke()/passed()/world()/by_id()/render()/rebuilt(): shared with
 * test_lumilang_repeat.c via lumilang_test_util.h, not copied. */
#include <stdlib.h>

#include "esp_err.h"
#include "lumilang_test_util.h"

#include "luminode.h"
#include "plug_doc.h"

int lumilang_builds_debug(void);   /* test-only (lumilang.c): how many screens were built */

/* The measured pool of the panel these figures were taken on, set before the
 * first lumilang_* call because lumilang_max_nodes() derives its ceiling from
 * whatever lv_mem_monitor() first reports and then keeps it. lv_mock.h has
 * the figure and the reason. */
#define POOL_TOTAL LVMOCK_POOL_TOTAL

/* --------------------------------------------------------------- inputs --- */

/* Every kind of binding a state can reach, on one screen: a label's text, a
 * bar's reading, a button's disabled state, and one conditional (`hidden`)
 * that a state can flip - which is the structural case. */
static const char *DOC =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}},"
    "{\"type\":\"bar\",\"id\":\"bar\",\"width\":\"fill\",\"height\":8,"
      "\"hidden\":{\"$\":\"shown\",\"eq\":0},"
      "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}},"
    "{\"type\":\"button\",\"id\":\"btn\",\"text\":\"Go\","
      "\"disabled\":{\"$\":\"busy\",\"eq\":1}}]}}";

/* The same document with one literal changed, for the changed-document case.
 * The tree is the same shape, so nothing but the text tells them apart - which
 * is the point: the renderer must not decide they are the same document. */
static const char *DOC_EDITED =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}},"
    "{\"type\":\"bar\",\"id\":\"bar\",\"width\":\"fill\",\"height\":8,"
      "\"hidden\":{\"$\":\"shown\",\"eq\":0},"
      "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}},"
    "{\"type\":\"button\",\"id\":\"btn\",\"text\":\"Stop\","
      "\"disabled\":{\"$\":\"busy\",\"eq\":1}}]}}";

static const char *DOC_LIST =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}},"
    "{\"type\":\"col\",\"id\":\"list\",\"each\":{\"$\":\"rows\"},\"children\":["
      "{\"type\":\"label\",\"id\":\"row\",\"text\":{\"$\":\".name\"}}]}]}}";

#define S_A "{\"time\":\"10:20:30\",\"pct\":40,\"shown\":1,\"busy\":0}"
/* Only bound VALUES move: the text, the reading and the disabled state. */
#define S_B "{\"time\":\"10:20:31\",\"pct\":41,\"shown\":1,\"busy\":1}"
/* `shown` flips, which decides whether the bar exists at all. */
#define S_HIDDEN "{\"time\":\"10:20:31\",\"pct\":41,\"shown\":0,\"busy\":1}"

/* A conditional style reference, and two classes that differ in SHAPE rather
 * than in paint. Before UI-19 a class could only repaint a node, so the worst
 * a mis-patched conditional `class` could do was leave the wrong colour up; now it
 * can leave the wrong geometry up, which is the same bug with a bigger blast
 * radius. The two widths are far apart so that a stale one is unmistakable. */
#define DOC_SCLASS \
    "{\"lumilang\":1," \
     "\"classes\":{\"wide_k\":{\"width\":80},\"narrow_k\":{\"width\":20}}," \
     "\"root\":{\"type\":\"col\",\"children\":[" \
     "{\"type\":\"box\",\"id\":\"k\"," \
       "\"class\":{\"$\":\"big\",\"eq\":1,\"then\":\"wide_k\",\"else\":\"narrow_k\"}}]}}"
#define S_BIG    "{\"big\":1}"
#define S_SMALL  "{\"big\":0}"

/* DOC's three widgets in a box whose size is its own, the bar holding a bound
 * label: a flip there builds or removes the bar alone (#1604). @req UI-15 */
#define DOC_GATE \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}}," \
    "{\"type\":\"box\",\"id\":\"bar\",\"width\":40,\"height\":20,\"hidden\":{\"$\":\"shown\",\"eq\":0}," \
      "\"children\":[{\"type\":\"label\",\"id\":\"pct\",\"text\":{\"$\":\"pct\"}}]}," \
    "{\"type\":\"button\",\"id\":\"btn\",\"text\":\"Go\",\"disabled\":{\"$\":\"busy\",\"eq\":1}}]}}"
#define S_SHOWN_42 "{\"time\":\"10:20:32\",\"pct\":42,\"shown\":1,\"busy\":1}"

#define L_TWO   "{\"time\":\"t\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"}]}"
#define L_THREE "{\"time\":\"t\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"},{\"name\":\"c\"}]}"
#define L_TWO_LATER "{\"time\":\"u\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"}]}"

/* DOC_LIST with rows that read a state key beside their item: a patch of that key must reach them. */
static const char *DOC_LIST_READS_STATE =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}},"
    "{\"type\":\"col\",\"id\":\"list\",\"each\":{\"$\":\"rows\"},\"children\":["
      "{\"type\":\"label\",\"id\":\"row\",\"text\":{\"$\":\"time\"}}]}]}}";

/* `height` is the one geometry property SPEC.md section 6 lets a binding reach -
 * a shape change (the box stays a box), not a structural one. */
static const char *DOC_HEIGHT =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,\"height\":{\"$\":\"h\"}}]}}";
#define S_H_A "{\"h\":40}"
#define S_H_B "{\"h\":90}"

/* Same binding, with a `min`: build() and the patch path must fall back to
 * it the same way when the state has nothing for `height` to read. */
static const char *DOC_HEIGHT_MIN =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,\"height\":{\"$\":\"h\",\"min\":20}}]}}";
#define S_H_MIN_ABSENT "{}"

/* `height`'s EXPR arm (UI-41): the same state-key fast-patch trigger the `$` arm
 * above already gets - `{"expr":"h"}` is the simplest expression that is
 * still genuinely an expression rather than a renamed `$`, one named
 * binding and nothing else. */
static const char *DOC_HEIGHT_EXPR =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,\"height\":{\"expr\":\"h\"}}]}}";
#define S_HE_A "{\"h\":40}"
#define S_HE_B "{\"h\":90}"

/* Same expr binding, with a `min`: an unresolved name inside the expression
 * must fall back to it identically at build and at patch time, the same
 * "absent -> min" contract DOC_HEIGHT_MIN above proves for the `$` arm. */
static const char *DOC_HEIGHT_EXPR_MIN =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"slat\",\"width\":40,\"height\":{\"expr\":\"h\",\"min\":20}}]}}";
#define S_HE_MIN_ABSENT "{}"

/* ------------------------------------------------------ the observation --- */
/* render_t/render()/rebuilt() are lumilang_test_util.h's, included above. */

/* ================================================== the fast path holds === */

static void a_state_only_change_does_not_rebuild_the_tree(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC, S_A, &rep);
    int nodes = rep.nodes;

    render_t r = render(DOC, S_B, &rep);

    start("a state-only change does not rebuild the tree");
    if (rebuilt(&r)) {
        broke("a state-only change rebuilt the tree: %d widget(s) were built "
              "and the screen object went #%d -> #%d. DEV-3 requires that "
              "updating a subject redraws only the widgets bound to it; this "
              "redrew all %d.",
              r.created, r.screen_before, r.screen_after, nodes);
    } else {
        passed();
    }

    start("and answers with the report of the screen that is up");
    if (rep.nodes != nodes) {
        broke("the report says %d node(s) where the screen on the glass has "
              "%d. A patched render describes the screen that is up.",
              rep.nodes, nodes);
    } else {
        passed();
    }
}

/* The other half, and without it the first check is worthless: a renderer that
 * patches nothing at all would pass "did not rebuild" and show a stale screen,
 * which is worse than the rebuild it replaced. */
static void a_state_only_change_updates_the_widgets_bound_to_it(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC, S_A, &rep);
    lumilang_load(DOC, S_B, &rep);
    lv_obj_t *scr = lv_screen_active();

    start("a state-only change updates the widgets bound to it");
    const char *txt = lv_label_get_text(by_id(scr, "txt"));
    int32_t bar = lv_bar_get_value(by_id(scr, "bar"));
    bool off = lv_obj_has_state(by_id(scr, "btn"), LV_STATE_DISABLED);
    if (strcmp(txt, "10:20:31") || bar != 41 || !off) {
        broke("a state-only change left the glass stale: text \"%s\" (want "
              "\"10:20:31\"), bar %d (want 41), disabled %s (want true). "
              "DEV-3 requires that updating a subject DOES redraw the widgets "
              "bound to it - not rebuilding is only half of it.",
              txt, (int) bar, off ? "true" : "false");
    } else {
        passed();
    }

    /* And back, because a rebuild used to get this for free: a `disabled` that
     * goes false has to take the state off, not merely fail to add it. */
    lumilang_load(DOC, S_A, &rep);
    start("and moves them back when the state moves back");
    if (lv_obj_has_state(by_id(lv_screen_active(), "btn"), LV_STATE_DISABLED) ||
        lv_bar_get_value(by_id(lv_screen_active(), "bar")) != 40) {
        broke("the state went back and the widgets did not: a patched value "
              "must be able to move in both directions.");
    } else {
        passed();
    }
}

/* @req UI-56 - `checked` is a value, patched like `disabled`, never a rebuild. */
static void a_checked_flip_patches_without_rebuilding(void)
{
    static const char *DOC_CHECKED =
        "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\":\"row\",\"id\":\"lamp\",\"checked\":{\"$\":\"on\",\"eq\":1},\"on\":{\"tap\":\"lamp.set\"}}]}}";
    lumilang_report_t rep;
    world();
    lumilang_load(DOC_CHECKED, "{\"on\":0}", &rep);
    render_t r = render(DOC_CHECKED, "{\"on\":1}", &rep);
    start("a checked flip patches the node without a rebuild");
    if (rebuilt(&r) || !lv_obj_has_state(by_id(lv_screen_active(), "lamp"), LV_STATE_CHECKED)) {
        broke("checked 0 -> 1: rebuilt %s, CHECKED %s", rebuilt(&r) ? "yes" : "no",
              lv_obj_has_state(by_id(lv_screen_active(), "lamp"), LV_STATE_CHECKED) ? "on" : "off");
    } else {
        passed();
    }
    r = render(DOC_CHECKED, "{\"on\":0}", &rep);
    start("and back");
    if (rebuilt(&r) || lv_obj_has_state(by_id(lv_screen_active(), "lamp"), LV_STATE_CHECKED)) {
        broke("checked 1 -> 0 rebuilt or left CHECKED on");
    } else {
        passed();
    }
}

/* ================================================== the fallback holds ==== */

/* The correctness half of DEV-3. "Only the widgets bound to it" is a promise
 * about a tree that stays the same shape; a change that alters the shape must
 * take the full rebuild, or the screen on the glass stops being the screen the
 * document and state describe. */
static void a_conditional_flipping_falls_back_to_a_rebuild(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC, S_A, &rep);
    int with_bar = rep.nodes;

    render_t r = render(DOC, S_HIDDEN, &rep);

    start("a conditional flipping falls back to a rebuild");
    if (!rebuilt(&r)) {
        broke("a state change that flips a `hidden` conditional was patched "
              "instead of rebuilt: no widget was built and the screen object "
              "is unchanged, so the tree on the glass is not the tree this "
              "document and state describe. Anything structural must fall "
              "back.");
    } else if (by_id(lv_screen_active(), "bar") != NULL) {
        broke("the bar's `hidden` now resolves true and the bar is still on "
              "the screen. A fallback that rebuilds the wrong tree is not a "
              "fallback.");
    } else if (rep.nodes != with_bar - 1) {
        broke("the rebuild reports %d node(s); hiding one node of %d should "
              "leave %d.", rep.nodes, with_bar, with_bar - 1);
    } else {
        passed();
    }
}

/* The same rule for a conditional that picks a CLASS rather than a `hidden`.
 *
 * fast_patch() refuses when any recorded LUMIP_COND resolves differently, and a
 * conditional `class` is recorded as one. That was already true when a class was
 * paint alone; UI-19 is why it now has to be tested, because a class carries
 * `width` and a patch that left the old class attached would leave the node the
 * old size - a stale screen rather than a stale colour. @req UI-19 @req DEV-3 */
static void a_conditional_style_class_falls_back_to_a_rebuild(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC_SCLASS, S_BIG, &rep);
    lv_obj_t *before = by_id(lv_screen_active(), "k");
    int32_t wide = before ? lv_obj_get_width(before) : -1;

    render_t r = render(DOC_SCLASS, S_SMALL, &rep);

    start("a conditional style class falls back to a rebuild");
    lv_obj_t *after = by_id(lv_screen_active(), "k");
    int32_t narrow = after ? lv_obj_get_width(after) : -1;
    if (wide != 80) {
        broke("the setup is wrong: the node should be 80 px wide under "
              "`wide_k` and it is %d.", (int) wide);
    } else if (!rebuilt(&r)) {
        broke("a state change that flips which CLASS a node names was patched "
              "instead of rebuilt. Since UI-19 a class carries `w`, so the "
              "node is still the shape the branch that went out gave it.");
    } else if (narrow != 20) {
        broke("after the rebuild the node is %d px wide; `narrow_k` says 20. "
              "A fallback that rebuilds the wrong tree is not a fallback.",
              (int) narrow);
    } else {
        passed();
    }
}

/* A list whose rows read only their item realises its rows again from a new array, in place: no screen rebuild. */
static void an_each_changing_length_patches_its_rows(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC_LIST, L_TWO, &rep);

    render_t r = render(DOC_LIST, L_THREE, &rep);

    start("an `each` array changing length realises the list's rows again, without rebuilding the screen");
    if (r.screen_after != r.screen_before) {
        broke("a list grew from two items to three and the screen was rebuilt: "
              "its rows read only their item, so only the list's rows are built again.");
    } else if (r.created == 0) {
        broke("a list grew from two items to three and no row was built: it still shows two.");
    } else {
        passed();
    }
}

/* A pick moving a border width a class the node always has states, beside a font every branch names alike. */
static const char *DOC_BORDER_PICK =
    "{\"lumilang\":1,\"classes\":{\"tag\":{\"border-width\":1,\"background-color\":\"surface-2\"},"
    "\"alarm\":{\"border-width\":3,\"background-color\":\"warn\",\"font\":\"title\"},"
    "\"calm\":{\"background-color\":\"surface-1\",\"font\":\"title\"}},"
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"row\",\"id\":\"tag\",\"children\":[{\"type\":\"label\",\"text\":\"P1\"}],"
    "\"class\":[\"tag\",{\"$\":\"level\",\"gt\":0,\"then\":\"alarm\",\"else\":\"calm\"}]}]}}";

/* That pick is painted again in place, its box keys with it: no widget is built and the box keeps its new border. */
static void a_border_pick_patches_in_place(void)
{
    lumilang_report_t report;
    world();
    lumilang_load(DOC_BORDER_PICK, "{\"level\":0}", &report);
    lv_obj_t *before = by_id(lv_screen_active(), "tag");
    render_t rendered = render(DOC_BORDER_PICK, "{\"level\":1}", &report);
    lv_obj_t *after = by_id(lv_screen_active(), "tag");
    int32_t border = after ? lv_obj_get_style_border_width(after, LV_PART_MAIN) : -1;
    start("a pick that moves a border its always-on class states, its font held, keeps the widget and takes the border");
    if (rebuilt(&rendered) || after != before) broke("%d widget(s) built, the box %s: a box key the node always has was rebuilt.",
                                              rendered.created, after == before ? "kept" : "replaced");
    else if (border != 3) broke("the box kept a %d px border; `alarm` says 3.", (int) border);
    else passed();
}

/* A list is one structural entry when its rows read only their item: a value beside it is patched, its rows kept. */
static void a_value_beside_a_list_patches_without_rebuilding(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC_LIST, L_TWO, &rep);

    render_t r = render(DOC_LIST, L_TWO_LATER, &rep);

    start("a value beside an `each` whose rows read only their item is patched, not rebuilt");
    const char *txt = lv_label_get_text(by_id(lv_screen_active(), "txt"));
    if (rebuilt(&r)) {
        broke("`time` moved beside a list whose rows read only `.name`, and the screen was rebuilt "
              "(%d widget(s) built). The list's array did not change, so its rows stand.", r.created);
    } else if (strcmp(txt, "u")) {
        broke("the patch left the label showing \"%s\", not \"u\".", txt);
    } else {
        passed();
    }

    world();
    lumilang_load(DOC_LIST_READS_STATE, L_TWO, &rep);
    r = render(DOC_LIST_READS_STATE, L_TWO_LATER, &rep);
    start("and a list whose rows read a state key takes the rebuild");
    if (!rebuilt(&r)) {
        broke("rows that read `time` were kept across a patch of `time`: they show the old value.");
    } else {
        passed();
    }
}

static void a_changed_document_falls_back_to_a_rebuild(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC, S_A, &rep);

    /* Same state, same geometry, same shape of tree - only the document text
     * differs, in one string literal. */
    render_t r = render(DOC_EDITED, S_A, &rep);

    start("a changed document falls back to a rebuild");
    if (!rebuilt(&r)) {
        broke("the document text changed and the renderer patched instead of "
              "rebuilding: no widget was built and the screen object is "
              "unchanged. Every recorded binding points into the retained "
              "document, so a different document is a different screen.");
    } else if (!strstr(lvmock_all_text(lv_screen_active()), "Stop")) {
        broke("the document changed its button's label to \"Stop\" and the "
              "screen does not show it.");
    } else {
        passed();
    }
}

/* Shared by both the `$` and `expr` arm's own "patches without rebuilding"
 * case (UI-41 added the second caller that justifies pulling this out) - a
 * bound `height` is a VALUE, not a COND: the box is always there, only its size
 * moves, so it takes the same path as the bar and the label above. */
static void assert_height_patches_without_rebuilding(const char *doc, const char *state_a,
                                                      const char *state_b, int32_t want_h,
                                                      const char *start_label)
{
    lumilang_report_t rep;
    world();
    lumilang_load(doc, state_a, &rep);

    render_t r = render(doc, state_b, &rep);

    start(start_label);
    if (rebuilt(&r)) {
        broke("a bound `h` rebuilt the tree: %d widget(s) were built and the "
              "screen object went #%d -> #%d.",
              r.created, r.screen_before, r.screen_after);
    } else {
        passed();
    }

    start("and moves the box to the new height");
    int32_t h = lv_obj_get_height(by_id(lv_screen_active(), "slat"));
    if (h != want_h) {
        broke("the box is %d px tall, want %d - the state moved and the "
              "widget did not.", (int) h, (int) want_h);
    } else {
        passed();
    }
}

static void a_bound_height_patches_without_rebuilding(void)
{
    assert_height_patches_without_rebuilding(DOC_HEIGHT, S_H_A, S_H_B, 90,
        "a bound height patches without rebuilding");
}

/* The expr arm's own state-key trigger (UI-41): build (resolve_size()) and
 * patch (patch_size()) both read size_value() - a change that broke the
 * patch alone would still show 40 here forever. */
static void an_expr_bound_height_patches_without_rebuilding(void)
{
    assert_height_patches_without_rebuilding(DOC_HEIGHT_EXPR, S_HE_A, S_HE_B, 90,
        "an expr-arm bound height patches without rebuilding");
}

/* Shared by both the `$` and `expr` arm's own "no state value" case: build()
 * and the patch path resolve a bound `height` with separate code (the `$` arm's
 * own comment on resolve_h(), lumilang_build.inc, says why), so an absent/
 * unresolved value is the one place they could disagree about the fallback
 * to `min`. */
static void assert_height_min_fallback_both_times(const char *doc, const char *state,
                                                   int32_t want_min, const char *build_label,
                                                   const char *patch_label, const char *disagree_why)
{
    lumilang_report_t rep;
    world();
    lumilang_load(doc, state, &rep);
    int32_t built = lv_obj_get_height(by_id(lv_screen_active(), "slat"));

    render_t r = render(doc, state, &rep);

    start(build_label);
    if (built != want_min) {
        broke("the box built at %d px, want %d (the binding's own `min`).",
              (int) built, (int) want_min);
    } else {
        passed();
    }

    start(patch_label);
    int32_t after = lv_obj_get_height(by_id(lv_screen_active(), "slat"));
    if (rebuilt(&r) || after != want_min) {
        broke("re-rendering the identical state moved the box from %d to "
              "%d px - %s.", (int) want_min, (int) after, disagree_why);
    } else {
        passed();
    }
}

static void a_bound_height_with_no_state_value_uses_min_both_times(void)
{
    assert_height_min_fallback_both_times(DOC_HEIGHT_MIN, S_H_MIN_ABSENT, 20,
        "a bound height with no state value uses `min` at build",
        "and the same absent value does not move it on a patch",
        "build() and patch_one() disagreed about the fallback for an "
        "absent bound height");
}

static void an_expr_bound_height_with_no_state_value_uses_min_both_times(void)
{
    assert_height_min_fallback_both_times(DOC_HEIGHT_EXPR_MIN, S_HE_MIN_ABSENT, 20,
        "an expr-arm bound height with no state value uses `min` at build",
        "and the same unresolved name does not move it on a patch",
        "build and patch disagreed about the fallback "
        "for an unresolved name in an expr-arm bound height");
}

/* A full patch table (LUMILANG_FAST_ENTRIES entries, four a label) plus one shape:
 * a constant `rotate` takes no entry and the table still patches; a bound one
 * overflows it and the document rebuilds. @req UI-50 @req UI-57 */
#define FAST_ENTRIES 256   /* lumilang_prop.inc's LUMILANG_FAST_ENTRIES: fewer never overflows it */
static bool rotate_rebuilds(const char *rotate)
{
    static char doc[FAST_ENTRIES / 4 * 110 + 256];
    int n = snprintf(doc, sizeof doc, "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[");
    for (int i = 0; i < FAST_ENTRIES / 4; i++)
        n += snprintf(doc + n, sizeof doc - (size_t) n, "{\"type\":\"label\",\"text\":{\"$\":\"t\"},\"hidden\":{\"$\":\"z\"},"
                      "\"width\":{\"$\":\"w\"},\"height\":{\"$\":\"w\"}},");
    snprintf(doc + n, sizeof doc - (size_t) n,
             "{\"type\":\"polygon\",\"width\":40,\"height\":40,\"points\":[[50,10],[90,50],[50,90]],"
             "\"rotate\":%s}]}}", rotate);
    lumilang_report_t rep;
    world();
    lumilang_load(doc, "{\"t\":\"a\",\"a\":0}", &rep);
    render_t r = render(doc, "{\"t\":\"b\",\"a\":90}", &rep);
    return rebuilt(&r);
}

static void a_constant_rotate_takes_no_patch_entry(void)
{
    start("a constant `rotate` takes no patch entry");
    if (rotate_rebuilds("22.5")) broke("a full table plus a constant rotate rebuilt: it took an entry");
    else passed();
    start("and a bound one takes one");
    if (!rotate_rebuilds("{\"$\":\"a\"}")) broke("a full table plus a bound rotate still patched");
    else passed();
}

/* ======================================== the document text is not kept === */

/* The caller's text, scribbled over and freed once lumilang_load() returns. */
static void render_and_drop(const char *doc, const char *state, lumilang_report_t *rep)
{
    size_t n = strlen(doc) + 1;
    char *copy = malloc(n);
    memcpy(copy, doc, n);
    lumilang_load(copy, state, rep);
    memset(copy, '#', n - 1);
    free(copy);
}

static render_t patch_state(const char *state, lumilang_report_t *rep, esp_err_t *err)
{
    render_t r;
    r.screen_before = lvmock_serial(lv_screen_active());
    lvmock_trace_reset();
    lvmock_free_measured();
    *err = lumilang_patch(state, rep);
    r.created = lvmock_created();
    r.screen_after = lvmock_serial(lv_screen_active());
    return r;
}

static void a_state_patch_needs_no_document_text(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC, S_A, &rep);
    int nodes = rep.nodes;
    render_t r = patch_state(S_B, &rep, &err);
    lv_obj_t *scr = lv_screen_active();

    start("lumilang_patch() moves bound values with the document text freed");
    const char *txt = lv_label_get_text(by_id(scr, "txt"));
    if (err != ESP_OK || rebuilt(&r) || rep.nodes != nodes) {
        broke("a value-only state was refused (%s), rebuilt the tree (%d built) "
              "or misreported it (%d nodes, want %d).",
              esp_err_to_name(err), r.created, rep.nodes, nodes);
    } else if (strcmp(txt, "10:20:31") || lv_bar_get_value(by_id(scr, "bar")) != 41 ||
               !lv_obj_has_state(by_id(scr, "btn"), LV_STATE_DISABLED)) {
        broke("the glass is stale after lumilang_patch(): text \"%s\".", txt);
    } else {
        passed();
    }
}

/* A state that hid the bar: the tree rebuilt from what was retained. */
static void bar_hidden_by_a_rebuild(const char *how, esp_err_t err, render_t *r,
                                    const lumilang_report_t *rep, int with_bar)
{
    bool bar = by_id(lv_screen_active(), "bar") != NULL;
    if (err != ESP_OK || !rebuilt(r) || bar || rep->nodes != with_bar - 1)
        broke("%s: %s, rebuilt %s, bar %s, %d nodes (want %d).", how, esp_err_to_name(err),
              rebuilt(r) ? "yes" : "no", bar ? "still up" : "gone", rep->nodes, with_bar - 1);
    else passed();
}

static void a_structural_state_patch_rebuilds_from_the_parsed_tree(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC, S_A, &rep);
    int with_bar = rep.nodes;
    render_t r = patch_state(S_HIDDEN, &rep, &err);

    start("a structural state rebuilds from the retained parsed tree");
    const char *txt = lv_label_get_text(by_id(lv_screen_active(), "txt"));
    if (strcmp(txt, "10:20:31")) broke("flipping `hidden` left the text \"%s\".", txt);
    else bar_hidden_by_a_rebuild("flipping `hidden` with no document text", err, &r, &rep, with_bar);

    patch_state(S_A, &rep, &err);
    start("and the bar comes back when the state moves back");
    if (err != ESP_OK || !by_id(lv_screen_active(), "bar") || rep.nodes != with_bar) {
        broke("the second rebuild from the retained tree lost the bar (%s, %d nodes).",
              esp_err_to_name(err), rep.nodes);
    } else {
        passed();
    }
}

/* A screen with a connector replaced by one without: the registry went with the first screen's last connector, so the new
 * screen's gate hides in place (a registry left standing refuses it as a route's cached anchors). @req UI-15 @req UI-37 */
#define DOC_ROUTE \
    "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"children\":[" \
    "{\"type\":\"line\",\"id\":\"ab\",\"route\":{\"from\":\"a.e\",\"to\":\"b.w\",\"shape\":\"straight\"}}," \
    "{\"type\":\"box\",\"id\":\"a\",\"width\":40,\"height\":20},{\"type\":\"box\",\"id\":\"b\",\"width\":40,\"height\":20}]}}"

static void a_gate_after_a_connector_screen_hides_in_place(void)
{
    lumilang_report_t report;
    esp_err_t status;
    world();
    render_and_drop(DOC_ROUTE, "{}", &report);
    render_and_drop(DOC_GATE, S_A, &report);
    lv_obj_t *bar = by_id(lv_screen_active(), "bar");
    render_t patched = patch_state(S_HIDDEN, &report, &status);
    start("a gate on the screen that replaced a connector screen hides in place, as on a first screen");
    if (status != ESP_OK || rebuilt(&patched) || !bar || by_id(lv_screen_active(), "bar") != bar || !lv_obj_has_flag(bar, LV_OBJ_FLAG_HIDDEN))
        broke("%s, %d built, bar %s.", esp_err_to_name(status), patched.created, bar ? "kept" : "missing");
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

/* The same text again with a state the patch cannot take: built from the retained tree, the text not parsed a
 * second time beside it (#3139). @req DEV-3 */
static void the_same_text_rebuilds_without_parsing_it_again(void)
{
    lumilang_report_t rep;
    world();
    render_and_drop(DOC, S_A, &rep);
    uint32_t from = next_parse();
    render_t r = render(DOC, S_HIDDEN, &rep);
    uint32_t parses = next_parse() - 1 - from;
    start("the same text with a state it cannot patch is built from the retained tree, the text not parsed again");
    if (!rebuilt(&r) || by_id(lv_screen_active(), "bar") || parses != 2)
        broke("rebuilt %s, bar %s, %u parses (want 2: the state, read by the patch and by the build).",
              rebuilt(&r) ? "yes" : "no", by_id(lv_screen_active(), "bar") ? "up" : "gone", (unsigned) parses);
    else passed();
}

/* DOC_GATE's widgets as built: a flip in its box must leave them, and the screen, where they are. */
static struct { lv_obj_t *scr, *txt, *btn, *bar; int nodes, builds; } g_up;

static bool gate_kept(void)
{
    return lv_screen_active() == g_up.scr && by_id(g_up.scr, "txt") == g_up.txt && by_id(g_up.scr, "btn") == g_up.btn &&
           lumilang_builds_debug() == g_up.builds;
}

static void flipping_back_shows_it_in_place(void);
static void a_shown_subtree_patches(lv_obj_t *bar);

/* A flip inside a box sized by itself: the bar alone is hidden, kept built, and comes back in its place with its
 * own binding patched from then on, building nothing (#1769). @req UI-15 @req DEV-3 */
static void a_hidden_flip_hides_only_that_subtree(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_GATE, S_A, &rep);
    g_up.scr = lv_screen_active();
    g_up.txt = by_id(g_up.scr, "txt");
    g_up.btn = by_id(g_up.scr, "btn");
    g_up.bar = by_id(g_up.scr, "bar");
    g_up.nodes = rep.nodes;
    g_up.builds = lumilang_builds_debug();

    render_t r = patch_state(S_HIDDEN, &rep, &err);
    start("a `hidden` that flips hides that subtree alone, kept; the screen and its other widgets stay");
    bool hid = err == ESP_OK && !rebuilt(&r) && r.created == 0 && gate_kept() && by_id(g_up.scr, "bar") == g_up.bar
            && g_up.bar && lv_obj_has_flag(g_up.bar, LV_OBJ_FLAG_HIDDEN);
    if (!hid || rep.nodes != g_up.nodes) broke("%s, %d built, %d nodes (want %d).", esp_err_to_name(err), r.created, rep.nodes, g_up.nodes);
    else passed();
    flipping_back_shows_it_in_place();
}

static void flipping_back_shows_it_in_place(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    patch_state("{\"time\":\"10:20:31\",\"pct\":43,\"shown\":0,\"busy\":1}", &rep, &err);   /* read by nothing: it is hidden */
    render_t r = patch_state("{\"time\":\"10:20:31\",\"pct\":43,\"shown\":1,\"busy\":1}", &rep, &err);
    lv_obj_t *bar = by_id(g_up.scr, "bar");
    const char *pct = by_id(g_up.scr, "pct") ? lv_label_get_text(by_id(g_up.scr, "pct")) : "(none)";
    start("flipping back shows the same subtree in its place, building nothing, with what moved while it was hidden");
    bool back = err == ESP_OK && r.created == 0 && gate_kept() && bar == g_up.bar && lv_obj_get_index(bar) == 1
             && !lv_obj_has_flag(bar, LV_OBJ_FLAG_HIDDEN) && !strcmp(pct, "43");
    if (!back || rep.nodes != g_up.nodes) broke("%s, %d built (want 0), bar at %d (want 1), pct \"%s\", %d nodes (want %d).",
                                                 esp_err_to_name(err), r.created, bar ? (int) lv_obj_get_index(bar) : -1, pct,
                                                 rep.nodes, g_up.nodes);
    else passed();
    a_shown_subtree_patches(bar);
}

static void a_shown_subtree_patches(lv_obj_t *bar)
{
    lumilang_report_t rep;
    esp_err_t err;
    render_t r = patch_state(S_SHOWN_42, &rep, &err);
    const char *pct = by_id(g_up.scr, "pct") ? lv_label_get_text(by_id(g_up.scr, "pct")) : "(none)";
    start("and the subtree it shows is patched like the rest");
    if (err != ESP_OK || rebuilt(&r) || strcmp(pct, "42") || by_id(g_up.scr, "bar") != bar) broke("%s, %d built, pct \"%s\".", esp_err_to_name(err), r.created, pct);
    else passed();
}

/* A button whose bound text's key leaves the state, and a bound verb inside a subtree its `hidden` builds alone (#3139):
 * neither rebuilds the screen. @req DEV-3 @req UI-15 */
#define DOC_KEY_TEXT \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}}," \
    "{\"type\":\"button\",\"id\":\"pw\",\"text\":{\"$\":\"pw\"}}," \
    "{\"type\":\"box\",\"id\":\"bar\",\"width\":80,\"height\":40,\"hidden\":{\"$\":\"shown\",\"eq\":0}," \
      "\"children\":[{\"type\":\"button\",\"id\":\"go\",\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}}}}]}]}}"

static const char *button_text(void)
{
    lv_obj_t *b = by_id(lv_screen_active(), "pw"), *l = b && lv_obj_get_child_count(b) ? lv_obj_get_child(b, 0) : NULL;
    return !l ? "(no label)" : lv_obj_has_flag(l, LV_OBJ_FLAG_HIDDEN) ? "(hidden)" : lv_label_get_text(l);
}

static void key_text_patched(const char *what, const char *state, const char *want)
{
    lumilang_report_t rep;
    esp_err_t err;
    int builds = lumilang_builds_debug();
    lv_obj_t *txt = by_id(lv_screen_active(), "txt");
    render_t r = patch_state(state, &rep, &err);
    start(what);
    if (err != ESP_OK || rebuilt(&r) || lumilang_builds_debug() != builds || by_id(lv_screen_active(), "txt") != txt
        || strcmp(button_text(), want))
        broke("%s, rebuilt %s, %d screen build(s), text %s (want %s).", esp_err_to_name(err), rebuilt(&r) ? "yes" : "no",
              lumilang_builds_debug() - builds, button_text(), want);
    else passed();
}

static void a_button_text_whose_key_leaves_is_hidden_in_place(void)
{
    lumilang_report_t rep;
    world();
    render_and_drop(DOC_KEY_TEXT, "{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.a\"}", &rep);
    key_text_patched("a button's text whose key leaves the state is hidden in place, building nothing",
                     "{\"time\":\"b\",\"shown\":1,\"verb\":\"go.a\"}", "(hidden)");
    key_text_patched("and shown with its new text when the key comes back",
                     "{\"time\":\"c\",\"pw\":\"On\",\"shown\":1,\"verb\":\"go.a\"}", "On");
    world();
    render_and_drop(DOC_KEY_TEXT, "{\"time\":\"a\",\"shown\":1,\"verb\":\"go.a\"}", &rep);
    key_text_patched("a button built without its text's key shows it when the key comes, building nothing",
                     "{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.a\"}", "Power");
}

static void a_verb_that_moves_rebuilds_only_its_subtree(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_KEY_TEXT, "{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.a\"}", &rep);
    int builds = lumilang_builds_debug();
    lv_obj_t *txt = by_id(lv_screen_active(), "txt"), *pw = by_id(lv_screen_active(), "pw");
    patch_state("{\"time\":\"a\",\"pw\":\"Power\",\"shown\":1,\"verb\":\"go.b\"}", &rep, &err);
    const char *tap = NULL, *chg = NULL;
    lv_obj_t *go = by_id(lv_screen_active(), "go");
    if (go) lumilang_node_verbs(go, &tap, &chg);
    start("a bound verb that moves inside a subtree its `hidden` builds alone rebuilds that subtree, not the screen");
    if (err != ESP_OK || lumilang_builds_debug() != builds || by_id(lv_screen_active(), "txt") != txt
        || by_id(lv_screen_active(), "pw") != pw || !tap || strcmp(tap, "go.b"))
        broke("%s, %d screen build(s), tap %s.", esp_err_to_name(err), lumilang_builds_debug() - builds, tap ? tap : "(none)");
    else passed();
}

/* DOC_GATE's bar holding what runs on its own (a group reading `tick`), and two pages on one key: neither is kept
 * hidden, so a hidden one runs nothing and holds no more pool than the document was admitted with. @req UI-15 @req CAP-1 */
#define DOC_GATE_TICK \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\":\"box\",\"id\":\"bar\",\"width\":40,\"height\":20,\"hidden\":{\"$\":\"shown\",\"eq\":0}," \
      "\"children\":[{\"type\":\"shapes\",\"width\":40,\"height\":20,\"children\":[" \
      "{\"type\":\"box\",\"width\":4,\"height\":4,\"at\":{\"x\":{\"expr\":\"tick % 100\"},\"y\":50}}]}]}]}}"
#define DOC_PAGES \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\":\"box\",\"id\":\"p0\",\"width\":40,\"height\":20,\"hidden\":{\"expr\":\"tab != 0\"}}," \
    "{\"type\":\"box\",\"id\":\"p1\",\"width\":40,\"height\":20,\"hidden\":{\"expr\":\"tab != 1\"}}]}}"

static void what_runs_or_a_page_is_removed_not_kept(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_GATE_TICK, "{\"shown\":1}", &rep);
    render_t r = patch_state("{\"shown\":0}", &rep, &err);
    start("a subtree that animates is removed when its `hidden` hides it, not kept");
    if (err != ESP_OK || rebuilt(&r) || by_id(lv_screen_active(), "bar")) broke("%s, rebuilt %d, bar %s.", esp_err_to_name(err), rebuilt(&r),
                                                                            by_id(lv_screen_active(), "bar") ? "kept" : "gone");
    else passed();

    world();
    render_and_drop(DOC_PAGES, "{\"tab\":0}", &rep);
    patch_state("{\"tab\":1}", &rep, &err);
    start("a page its key leaves is removed, not kept");
    if (err != ESP_OK || by_id(lv_screen_active(), "p0") || !by_id(lv_screen_active(), "p1"))
        broke("%s, p0 %s.", esp_err_to_name(err), by_id(lv_screen_active(), "p0") ? "kept" : "gone");
    else passed();
}

/* Two subtrees on two keys, each its own `hidden`'s: `a` up and kept when hidden, `b` built when shown, before `z`. */
#define DOC_TWO_GATES \
    "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":200,\"height\":120,\"children\":[" \
    "{\"type\":\"box\",\"id\":\"a\",\"width\":40,\"height\":20,\"hidden\":{\"$\":\"a\",\"eq\":0}," \
      "\"children\":[{\"type\":\"label\",\"text\":{\"$\":\"pct\"}}]}," \
    "{\"type\":\"box\",\"id\":\"b\",\"width\":40,\"height\":20,\"hidden\":{\"$\":\"b\",\"eq\":0}," \
      "\"children\":[{\"type\":\"label\",\"text\":{\"$\":\"pct\"}}]}," \
    "{\"type\":\"label\",\"id\":\"z\",\"text\":\"z\"}]}}"

/* No room past the reserve while `a` is kept hidden: what `a` holds is what `b`'s build needs. */
static size_t short_while_kept(void)
{
    lv_obj_t *a = by_id(lv_screen_active(), "a");
    return a && lv_obj_has_flag(a, LV_OBJ_FLAG_HIDDEN) ? LUMINODE_HEAP_RESERVE : SIZE_MAX / 4;
}

static size_t one_reserve_spare(void) { return LUMINODE_HEAP_RESERVE * 3 / 2; }

/* With less than a second reserve free where documents live, a subtree hidden again is removed, not kept. @req UI-15 @req CAP-6 */
static void a_subtree_is_not_kept_short_of_a_second_reserve(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_TWO_GATES, "{\"a\":1,\"b\":0,\"pct\":1}", &rep);
    size_t (*real)(void) = luminode_heap_free;
    luminode_heap_free = one_reserve_spare;
    patch_state("{\"a\":0,\"b\":0,\"pct\":1}", &rep, &err);
    luminode_heap_free = real;
    start("with less than a second reserve free, a subtree hidden again is removed, not kept");
    if (err != ESP_OK || by_id(lv_screen_active(), "a")) broke("%s, a %s.", esp_err_to_name(err), by_id(lv_screen_active(), "a") ? "kept" : "gone");
    else passed();
}

static const char *shown_as(lv_obj_t *o) { return !o ? "missing" : lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) ? "hidden" : "shown"; }

static void after_a_yield_none_is_kept(int builds);

/* A build short of memory while a subtree is kept hidden: the kept one goes and the build is tried again, so what
 * built before subtrees were kept still builds (#1809). @req UI-15 @req CAP-6 */
static void a_kept_subtree_yields_to_a_build_short_of_memory(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_TWO_GATES, "{\"a\":1,\"b\":0,\"pct\":1}", &rep);
    int builds = lumilang_builds_debug();
    size_t (*real)(void) = luminode_heap_free;
    luminode_heap_free = short_while_kept;
    patch_state("{\"a\":0,\"b\":1,\"pct\":2}", &rep, &err);
    luminode_heap_free = real;
    lv_obj_t *scr = lv_screen_active(), *a = by_id(scr, "a"), *b = by_id(scr, "b");
    int at = b ? (int) lv_obj_get_index(b) : -1;
    start("a build short of memory while a subtree is kept hidden: the kept one is removed and the build succeeds");
    if (err != ESP_OK || lumilang_builds_debug() != builds || a || strcmp(shown_as(b), "shown") || at != 0)
        broke("%s, %d screen builds, a %s, b %s at %d (want 0).", esp_err_to_name(err), lumilang_builds_debug() - builds,
              shown_as(a), shown_as(b), at);
    else passed();
    after_a_yield_none_is_kept(builds);
}

static void after_a_yield_none_is_kept(int builds)
{
    lumilang_report_t rep;
    esp_err_t err;
    patch_state("{\"a\":1,\"b\":0,\"pct\":3}", &rep, &err);
    lv_obj_t *scr = lv_screen_active();
    start("and after it, a subtree hidden again is removed, not kept, until the next screen build");
    if (err != ESP_OK || lumilang_builds_debug() != builds || by_id(scr, "b") || !by_id(scr, "a"))
        broke("%s, %d screen builds, b %s, a %s.", esp_err_to_name(err), lumilang_builds_debug() - builds, shown_as(by_id(scr, "b")),
              shown_as(by_id(scr, "a")));
    else passed();
}

/* A layer's widgets are patched with the screen's; only showing or dismissing it rebuilds (#1741). @req DEV-3 @req UI-8 */
#define DOC_LAYER \
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}}]}," \
    "\"layers\":[{\"id\":\"s\",\"hidden\":{\"$\":\"open\",\"lt\":1},\"root\":{\"type\":\"label\",\"id\":\"in\",\"text\":{\"$\":\"time\"}}}]}"

static void a_patch_on_a_page_with_a_layer_does_not_rebuild(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC_LAYER, "{\"time\":\"a\",\"open\":1}", &rep);
    int builds = lumilang_builds_debug();
    lv_obj_t *in = by_id(lv_layer_top(), "in");
    render_t r = patch_state("{\"time\":\"b\",\"open\":1}", &rep, &err);
    start("a value under an open layer patches the screen and the layer, building nothing");
    if (err != ESP_OK || rebuilt(&r) || lumilang_builds_debug() != builds || !in || by_id(lv_layer_top(), "in") != in ||
        strcmp(lv_label_get_text(in), "b") || strcmp(lv_label_get_text(by_id(lv_screen_active(), "txt")), "b"))
        broke("%s, rebuilt %s, builds %d -> %d.", esp_err_to_name(err), rebuilt(&r) ? "yes" : "no", builds, lumilang_builds_debug());
    else passed();

    patch_state("{\"time\":\"b\",\"open\":0}", &rep, &err);
    start("and dismissing the layer takes it away");
    if (err != ESP_OK || by_id(lv_layer_top(), "in")) broke("%s, the layer is %s.", esp_err_to_name(err), by_id(lv_layer_top(), "in") ? "still up" : "gone");
    else passed();
}

/* A screen deleted by anything but a render takes its layers with it: an overlay over nothing would stay on the top layer. @req UI-8 */
static void a_layer_goes_with_a_screen_somebody_else_deletes(void)
{
    lumilang_report_t report;
    world();
    render_and_drop(DOC_LAYER, "{\"time\":\"a\",\"open\":1}", &report);
    bool layer_up = by_id(lv_layer_top(), "in") != NULL;
    lv_obj_t *old = lv_screen_active(), *mine = lv_obj_create(NULL);
    lv_screen_load(mine);
    lv_obj_delete(old);
    start("a layer is gone from the top layer once its screen is deleted by somebody else");
    if (!layer_up || by_id(lv_layer_top(), "in")) broke("the layer was %s, and is %s after.", layer_up ? "up" : "never up", by_id(lv_layer_top(), "in") ? "still there" : "gone");
    else passed();
}

/* A sheet rendered over the screen leaves the screen's patch recording alone: the next value still patches in place. @req DEV-3 */
static void a_sheet_render_leaves_the_screens_patch_recording(void)
{
    lumilang_report_t report, sheet_report;
    esp_err_t patched;
    world();
    render_and_drop(DOC, S_A, &report);
    lv_obj_t *sheet = lv_obj_create(lv_layer_top());
    esp_err_t drawn = lumilang_load_into(sheet, DOC_EDITED, S_A, &sheet_report);
    render_t after = patch_state(S_B, &report, &patched);
    start("a sheet rendered over the screen does not make the screen's next value rebuild");
    if (drawn != ESP_OK || patched != ESP_OK || rebuilt(&after) || strcmp(lv_label_get_text(by_id(lv_screen_active(), "txt")), "10:20:31"))
        broke("sheet %s, patch %s, rebuilt %s.", esp_err_to_name(drawn), esp_err_to_name(patched), rebuilt(&after) ? "yes" : "no");
    else passed();
}

/* A screen build drops the corner cache the last screen left in the pool; a sheet over a screen leaves it to that screen. @req CAP-10 */
static void a_screen_drops_the_corner_cache_and_a_sheet_keeps_it(void)
{
    lumilang_report_t report;
    world();
    int before = lvmock_mask_cleanups();
    lumilang_load(DOC, S_A, &report);
    int by_screen = lvmock_mask_cleanups() - before;
    lv_obj_t *sheet = lv_obj_create(lv_layer_top());
    lumilang_load_into(sheet, DOC_EDITED, S_A, &report);
    int by_sheet = lvmock_mask_cleanups() - before - by_screen;
    start("a screen build drops the corner cache once, and a sheet over it does not");
    if (by_screen != 1 || by_sheet != 0) broke("the screen dropped it %d times and the sheet %d times, not 1 and 0.", by_screen, by_sheet);
    else passed();
}

/* A render reports how deep the document nests. @req DEV-21 */
static void a_render_reports_its_depth(void)
{
    lumilang_report_t report;
    world();
    render_and_drop(DOC, S_A, &report);
    start("a render reports the widget levels the document nests");
    if (report.depth < 2) broke("a column holding a label and a bar reports depth %d.", report.depth);
    else passed();
}

/* The rebuild and its restore are both refused: a stated reason, not a blank,
 * and no retained document left to patch against. A flip that must build is
 * refused before it builds, so the screen rebuild is what is refused. @req DEV-9 @req CAP-1 */
static void a_refused_structural_patch_leaves_a_reason(void)
{
    lumilang_report_t rep;
    world();
    lvmock_free_measured();
    render_and_drop(DOC, S_HIDDEN, &rep);
    lvmock_free_report(0);
    esp_err_t err = lumilang_patch(S_A, &rep);
    lvmock_free_measured();

    start("a refused rebuild from the retained tree says why on the glass");
    const char *said = lvmock_all_text(lv_screen_active());
    if (err != ESP_ERR_NO_MEM || !strstr(said, "Screen refused")) {
        broke("with no pool the patch answered %s and the glass says \"%s\".",
              esp_err_to_name(err), said);
    } else if (lumilang_patch(S_HIDDEN, &rep) != ESP_ERR_INVALID_STATE) {
        broke("after the reason screen a patch still found a document to patch.");
    } else {
        passed();
    }
}

static void a_state_patch_over_a_foreign_screen_is_refused(void)
{
    lumilang_report_t rep;
    world();
    lumilang_load(DOC, S_A, &rep);
    lv_obj_t *mine = lv_obj_create(NULL);
    lv_screen_load(mine);
    esp_err_t err = lumilang_patch(S_B, &rep);

    start("lumilang_patch() refuses a screen lumilang_load() did not build");
    if (err != ESP_ERR_INVALID_STATE || lv_screen_active() != mine) {
        broke("over somebody else's screen it answered %s and %s the screen.",
              esp_err_to_name(err), lv_screen_active() == mine ? "kept" : "replaced");
    } else {
        passed();
    }
}

/* ========================================================================== */

/* A document read in pieces as they arrive renders what its text renders,
 * and is the same document to the renderer: the same text again only
 * patches. @req CAP-6 */
static void a_streamed_document_is_the_same_document(void)
{
    lumilang_report_t rep;
    world();
    render_and_drop(DOC, S_A, &rep);
    int nodes = rep.nodes;
    uint64_t text_id = lumilang_doc_id();

    const plug_doc_ops_t *ops = &plug_doc_luminode_ops;
    plug_doc_reader_t *r = ops->begin();
    size_t len = strlen(DOC);
    for (size_t at = 0; r && at < len; at += 5) ops->feed(r, DOC + at, len - at < 5 ? len - at : 5);
    plug_doc_err_t why = { "", 0, 0 };
    plug_doc_t *doc = r ? ops->end(r, &why) : NULL;
    uint64_t fp = 0;
    size_t n = 0;
    luminode_doc_t *tree = doc ? plug_doc_unwrap(doc, &fp, &n) : NULL;

    world();
    lvmock_trace_reset();
    esp_err_t err = lumilang_load_parsed(tree, fp, n, S_A, &rep);
    start("a document read in five-byte pieces renders as its text does");
    if (err != ESP_OK || rep.nodes != nodes || lumilang_doc_id() != text_id) {
        broke("read in pieces: %s (%s), %d nodes (want %d), id %llx (want %llx).",
              esp_err_to_name(err), why.why, rep.nodes, nodes,
              (unsigned long long) lumilang_doc_id(), (unsigned long long) text_id);
    } else {
        render_t again = render(DOC, S_B, &rep);
        if (rebuilt(&again)) broke("its text afterwards rebuilt the tree (%d built).", again.created);
        else passed();
    }
}

static luminode_doc_t *tree_of(const char *json)
{
    return luminode_parse(json, strlen(json), NULL);
}

/* A state handed over parsed (lumilang-remote's, merged as trees) patches what
 * its text patches, and one the patch cannot take reaches the rebuild.
 * @req CAP-6 */
static void a_state_given_as_a_tree_is_the_state(void)
{
    lumilang_report_t rep;
    esp_err_t err;
    world();
    render_and_drop(DOC, S_A, &rep);
    int with_bar = rep.nodes;
    lumilang_state_give(tree_of(S_B));
    render_t r = patch_state(lumilang_state_tree, &rep, &err);
    const char *txt = lv_label_get_text(by_id(lv_screen_active(), "txt"));
    start("a state given as a tree patches in place as its text does");
    if (err != ESP_OK || rebuilt(&r) || strcmp(txt, "10:20:31"))
        broke("given as a tree: %s, rebuilt %s, text \"%s\".", esp_err_to_name(err),
              rebuilt(&r) ? "yes" : "no", txt);
    else passed();

    lumilang_state_give(tree_of(S_HIDDEN));
    r = patch_state(lumilang_state_tree, &rep, &err);
    start("and a structural one given as a tree reaches the rebuild");
    bar_hidden_by_a_rebuild("a structural tree state", err, &r, &rep, with_bar);
}

/* A refused document says where it broke, in the report a caller reads.
 * @req SEC-7 */
static void a_refused_document_says_where(void)
{
    lumilang_report_t rep;
    world();
    esp_err_t err = lumilang_load("{\n\"lumilang\":1,}", NULL, &rep);
    start("a document that does not parse is refused at its line and column");
    if (err == ESP_OK || rep.err_line != 2 || rep.err_col != 11)
        broke("%s at %d:%d, want a refusal at 2:11.", esp_err_to_name(err), rep.err_line, rep.err_col);
    else passed();
}

/* @req UI-132 - a text list is a bound text: its parts patch in place, and a state that moved none of its keys reads none of its parts. */
#define DOC_TEXT_LIST \
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"label\",\"id\":\"n\",\"text\":[\"home \",{\"$\":\"home\"},\" of \",{\"$\":\"people\"}]}," \
    "{\"type\":\"label\",\"id\":\"t\",\"text\":[{\"expr\":\"floor(t / 60)\",\"digits\":2},\":\",{\"expr\":\"wrap(t, 60)\",\"digits\":2}]}," \
    "{\"type\":\"button\",\"id\":\"b\",\"text\":[\"Go \",{\"$\":\"home\",\"step\":0.5}]}," \
    "{\"type\":\"label\",\"id\":\"other\",\"text\":{\"$\":\"other\"}}]}}"

static const char *text_list_of(const char *id)
{
    lv_obj_t *object = by_id(lv_screen_active(), id);
    lv_obj_t *label = object && !strcmp(id, "b") && lv_obj_get_child_count(object) ? lv_obj_get_child(object, 0) : object;
    return label ? lv_label_get_text(label) : "(none)";
}

static void a_text_list_patches_in_place_and_reads_only_its_keys(void)
{
    lumilang_report_t report;
    esp_err_t status;
    uint32_t skipped = 0, missed = 0, skipped_before, missed_before;
    world();
    lumilang_keys_debug_verify(true);
    lumilang_load(DOC_TEXT_LIST, "{\"home\":2,\"people\":4,\"t\":425,\"other\":1}", &report);
    start("a text list builds joined: keys, expressions with digits, a step");
    if (strcmp(text_list_of("n"), "home 2 of 4") || strcmp(text_list_of("t"), "07:05") || strcmp(text_list_of("b"), "Go 2.0"))
        broke("the lists read \"%s\", \"%s\", \"%s\".", text_list_of("n"), text_list_of("t"), text_list_of("b"));
    else passed();

    render_t patched = patch_state("{\"home\":3,\"people\":4,\"t\":65,\"other\":1}", &report, &status);
    start("a state that moved their keys patches them in place, building nothing");
    if (status != ESP_OK || rebuilt(&patched) || strcmp(text_list_of("n"), "home 3 of 4") || strcmp(text_list_of("t"), "01:05") || strcmp(text_list_of("b"), "Go 3.0"))
        broke("%s, rebuilt %s: \"%s\", \"%s\", \"%s\".", esp_err_to_name(status), rebuilt(&patched) ? "yes" : "no", text_list_of("n"), text_list_of("t"), text_list_of("b"));
    else passed();

    lumilang_keys_debug_counts(&skipped_before, &missed_before);
    patched = patch_state("{\"home\":3,\"people\":4,\"t\":65,\"other\":2}", &report, &status);
    lumilang_keys_debug_counts(&skipped, &missed);
    start("a state that moved another key passes every list over, and reading them anyway finds nothing moved");
    if (status != ESP_OK || rebuilt(&patched) || skipped - skipped_before < 3 || missed != missed_before || strcmp(text_list_of("n"), "home 3 of 4"))
        broke("%s: %u passed over (want 3 at least), %u moved though passed over.", esp_err_to_name(status), (unsigned) (skipped - skipped_before),
              (unsigned) (missed - missed_before));
    else passed();
    lumilang_keys_debug_verify(false);
}

static void a_text_list_key_with_no_value_prints_nothing_in_place(void)
{
    lumilang_report_t report;
    esp_err_t status;
    world();
    lumilang_load(DOC_TEXT_LIST, "{\"home\":3,\"people\":4,\"t\":65,\"other\":2}", &report);
    patch_state("{\"home\":3,\"t\":65,\"other\":2}", &report, &status);
    start("a key with no value prints nothing, in place");
    if (strcmp(text_list_of("n"), "home 3 of ")) broke("the list reads \"%s\".", text_list_of("n"));
    else passed();
}

/* @req UI-132 @req CAP-1 - past its pool a document of text lists is refused, and one of plain bound labels of the same count is not. */
static void a_document_of_text_lists_past_the_pool_is_refused(void)
{
    char lists[2][1024];
    lumilang_report_t report;
    for (int kind = 0; kind < 2; kind++) {
        char *at = lists[kind];
        at += sprintf(at, "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[");
        for (int count = 0; count < 10; count++)
            at += sprintf(at, "%s{\"type\":\"label\",\"text\":%s}", count ? "," : "", kind ? "[{\"$\":\"a\"},{\"$\":\"b\"}]" : "{\"$\":\"a\"}");
        sprintf(at, "]}}");
    }
    start("a document of text lists the pool cannot hold is refused, not built; plain bound labels fit that pool");
    uint32_t fits = 0;
    esp_err_t plain = ESP_ERR_NO_MEM, joined = ESP_OK;
    for (uint32_t pool = 4096; pool < 60000 && plain != ESP_OK; pool += 64) {   /* the smallest pool that admits ten plain bound labels */
        lvmock_pool(pool, 256);
        world();
        plain = lumilang_load(lists[0], "{\"a\":1,\"b\":2}", &report);
        fits = pool;
    }
    lvmock_pool(fits, 256);
    world();
    joined = lumilang_load(lists[1], "{\"a\":1,\"b\":2}", &report);
    lvmock_pool(POOL_TOTAL, 256);
    if (plain != ESP_OK || joined != ESP_ERR_NO_MEM) broke("at %u B plain %s, lists %s (want ok and no memory).", (unsigned) fits, esp_err_to_name(plain), esp_err_to_name(joined));
    else passed();
}

int main(void)
{
    lvmock_pool(POOL_TOTAL, 256);

    printf("DEV-3 — \"updating a subject redraws only the widgets bound to "
           "it\"\n\n");

    a_state_only_change_does_not_rebuild_the_tree();
    a_state_only_change_updates_the_widgets_bound_to_it();
    a_checked_flip_patches_without_rebuilding();
    a_conditional_flipping_falls_back_to_a_rebuild();
    a_conditional_style_class_falls_back_to_a_rebuild();
    a_border_pick_patches_in_place();
    an_each_changing_length_patches_its_rows();
    a_value_beside_a_list_patches_without_rebuilding();
    a_changed_document_falls_back_to_a_rebuild();
    a_bound_height_patches_without_rebuilding();
    a_bound_height_with_no_state_value_uses_min_both_times();
    an_expr_bound_height_patches_without_rebuilding();
    an_expr_bound_height_with_no_state_value_uses_min_both_times();
    a_constant_rotate_takes_no_patch_entry();
    a_state_patch_needs_no_document_text();
    a_structural_state_patch_rebuilds_from_the_parsed_tree();
    the_same_text_rebuilds_without_parsing_it_again();
    a_hidden_flip_hides_only_that_subtree();
    a_gate_after_a_connector_screen_hides_in_place();
    a_button_text_whose_key_leaves_is_hidden_in_place();
    a_text_list_patches_in_place_and_reads_only_its_keys();
    a_text_list_key_with_no_value_prints_nothing_in_place();
    a_document_of_text_lists_past_the_pool_is_refused();
    a_verb_that_moves_rebuilds_only_its_subtree();
    what_runs_or_a_page_is_removed_not_kept();
    a_kept_subtree_yields_to_a_build_short_of_memory();
    a_subtree_is_not_kept_short_of_a_second_reserve();
    a_patch_on_a_page_with_a_layer_does_not_rebuild();
    a_layer_goes_with_a_screen_somebody_else_deletes();
    a_sheet_render_leaves_the_screens_patch_recording();
    a_screen_drops_the_corner_cache_and_a_sheet_keeps_it();
    a_render_reports_its_depth();
    a_refused_structural_patch_leaves_a_reason();
    a_state_patch_over_a_foreign_screen_is_refused();
    a_streamed_document_is_the_same_document();
    a_state_given_as_a_tree_is_the_state();
    a_refused_document_says_where();

    printf("\nDEV-3: %d check(s), %d failure(s)\n", checks, fails);
    if (fails) {
        printf("\nDEV-3 is `done` in requirements.yml. A `done` requirement "
               "that stops being true\nis the defect this file exists to "
               "catch; `reqtrace check` cannot see it, because it\nverifies "
               "that markers resolve and not that `accepts` lines are met.\n"
               "~/research/lumilang-fastpath.md is what the behaviour is and why."
               "\n");
    }
    return fails ? 1 : 0;
}
