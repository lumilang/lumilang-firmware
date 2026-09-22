/*
 * DEV-3, kept true: "updating a subject redraws only the widgets bound to it".
 * @req DEV-3
 *
 *     python3 panel/test/test_lumilang_dev3.py
 *
 * This suite exists because that acceptance line was FALSE for as long as
 * lumilang_render() has worked the way it did, and nothing went red. DEV-3 is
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
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "lumilang.h"
#include "lvmock/lv_mock.h"

/* The measured pool of the panel these figures were taken on, set before the
 * first lumilang_* call because lumilang_max_nodes() derives its ceiling from
 * whatever lv_mem_monitor() first reports and then keeps it. lv_mock.h has
 * the figure and the reason. */
#define POOL_TOTAL LVMOCK_POOL_TOTAL

static int checks, fails;

/* The check in progress, or NULL between them - and it is cleared as each one
 * reports, not merely set as each one begins. That is load-bearing, because
 * every test here renders its fixture BEFORE it names what it is about to
 * assert:
 *
 *     render_t r = render(DOC, S_HIDDEN, &rep);      <- can fail
 *     start("a conditional flipping falls back to a rebuild");
 *
 * so a setup render that lumilang_render() refuses reports with no check in
 * progress. Printing `current` unconditionally then gave `FAIL (null)` on the
 * first test and, on every later one, the name of the PREVIOUS check - which
 * blames a promise that had already been kept. A file whose entire claim is
 * that a failure names the requirement in a sentence must not name the wrong
 * requirement, and must not print "(null)" at the moment somebody is meeting
 * it for the first time. */
static const char *current;

static void start(const char *what)
{
    current = what;
    checks++;
}

/* A failure names the requirement and says what happened in a sentence, not a
 * count. Somebody meets this file for the first time when it goes red, and at
 * that moment the useful thing is which promise broke, not which integer -
 * or, when nothing was being checked yet, that the fixture broke and none of
 * what follows means anything. */
static void broke(const char *fmt, ...)
{
    va_list ap;
    fails++;
    if (current) {
        printf("  FAIL  %s\n", current);
    } else {
        printf("  FAIL  setting up, before any check had started - the "
               "fixture broke, not a promise\n");
    }
    printf("        ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    current = NULL;
}

static void passed(void)
{
    printf("  ok    %s\n", current);
    current = NULL;
}

/* ---------------------------------------------------------------- world --- */

static void world(void)
{
    lvmock_boot(480, 320);
    lumilang_set_dpi(150);
    lumilang_set_shape("rect");
    lumilang_set_scale(1.0f);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
}

static lv_obj_t *by_id(lv_obj_t *o, const char *id)
{
    const char *u = (const char *) lv_obj_get_user_data(o);
    if (u && !strcmp(u, id)) return o;
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *f = by_id(lv_obj_get_child(o, i), id);
        if (f) return f;
    }
    return NULL;
}

/* --------------------------------------------------------------- inputs --- */

/* Every kind of binding a state can reach, on one screen: a label's text, a
 * bar's reading, a button's disabled state, and one conditional (`hidden`)
 * that a state can flip - which is the structural case. */
static const char *DOC =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}},"
    "{\"t\":\"bar\",\"id\":\"bar\",\"w\":\"fill\",\"h\":8,"
      "\"hidden\":{\"$\":\"shown\",\"eq\":0},"
      "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}},"
    "{\"t\":\"button\",\"id\":\"btn\",\"text\":\"Go\","
      "\"disabled\":{\"$\":\"busy\",\"eq\":1}}]}}";

/* The same document with one literal changed, for the changed-document case.
 * The tree is the same shape, so nothing but the text tells them apart - which
 * is the point: the renderer must not decide they are the same document. */
static const char *DOC_EDITED =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}},"
    "{\"t\":\"bar\",\"id\":\"bar\",\"w\":\"fill\",\"h\":8,"
      "\"hidden\":{\"$\":\"shown\",\"eq\":0},"
      "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}},"
    "{\"t\":\"button\",\"id\":\"btn\",\"text\":\"Stop\","
      "\"disabled\":{\"$\":\"busy\",\"eq\":1}}]}}";

static const char *DOC_LIST =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"label\",\"id\":\"txt\",\"text\":{\"$\":\"time\"}},"
    "{\"t\":\"col\",\"id\":\"list\",\"each\":{\"$\":\"rows\"},\"children\":["
      "{\"t\":\"label\",\"id\":\"row\",\"text\":{\"$\":\".name\"}}]}]}}";

#define S_A "{\"time\":\"10:20:30\",\"pct\":40,\"shown\":1,\"busy\":0}"
/* Only bound VALUES move: the text, the reading and the disabled state. */
#define S_B "{\"time\":\"10:20:31\",\"pct\":41,\"shown\":1,\"busy\":1}"
/* `shown` flips, which decides whether the bar exists at all. */
#define S_HIDDEN "{\"time\":\"10:20:31\",\"pct\":41,\"shown\":0,\"busy\":1}"

/* A conditional style reference, and two classes that differ in SHAPE rather
 * than in paint. Before UI-19 a class could only repaint a node, so the worst
 * a mis-patched conditional `s` could do was leave the wrong colour up; now it
 * can leave the wrong geometry up, which is the same bug with a bigger blast
 * radius. The two widths are far apart so that a stale one is unmistakable. */
#define DOC_SCLASS \
    "{\"lumilang\":1," \
     "\"styles\":{\"wide_k\":{\"w\":80},\"narrow_k\":{\"w\":20}}," \
     "\"root\":{\"t\":\"col\",\"children\":[" \
     "{\"t\":\"box\",\"id\":\"k\"," \
       "\"s\":{\"$\":\"big\",\"eq\":1,\"then\":\"wide_k\",\"else\":\"narrow_k\"}}]}}"
#define S_BIG    "{\"big\":1}"
#define S_SMALL  "{\"big\":0}"

#define L_TWO   "{\"time\":\"t\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"}]}"
#define L_THREE "{\"time\":\"t\",\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"},{\"name\":\"c\"}]}"

/* `h` is the one geometry property SPEC.md section 6 lets a binding reach -
 * a shape change (the box stays a box), not a structural one. */
static const char *DOC_HEIGHT =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"box\",\"id\":\"slat\",\"w\":40,\"h\":{\"$\":\"h\"}}]}}";
#define S_H_A "{\"h\":40}"
#define S_H_B "{\"h\":90}"

/* Same binding, with a `min`: build() and the patch path must fall back to
 * it the same way when the state has nothing for `h` to read. */
static const char *DOC_HEIGHT_MIN =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"box\",\"id\":\"slat\",\"w\":40,\"h\":{\"$\":\"h\",\"min\":20}}]}}";
#define S_H_MIN_ABSENT "{}"

/* `h`'s EXPR arm (UI-41): the same state-key fast-patch trigger the `$` arm
 * above already gets - `{"expr":"h"}` is the simplest expression that is
 * still genuinely an expression rather than a renamed `$`, one named
 * binding and nothing else. */
static const char *DOC_HEIGHT_EXPR =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"box\",\"id\":\"slat\",\"w\":40,\"h\":{\"expr\":\"h\"}}]}}";
#define S_HE_A "{\"h\":40}"
#define S_HE_B "{\"h\":90}"

/* Same expr binding, with a `min`: an unresolved name inside the expression
 * must fall back to it identically at build and at patch time, the same
 * "absent -> min" contract DOC_HEIGHT_MIN above proves for the `$` arm. */
static const char *DOC_HEIGHT_EXPR_MIN =
    "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
    "{\"t\":\"box\",\"id\":\"slat\",\"w\":40,\"h\":{\"expr\":\"h\",\"min\":20}}]}}";
#define S_HE_MIN_ABSENT "{}"

/* ------------------------------------------------------ the observation --- */

/* What a render did to the tree, which is the only thing this file measures. */
typedef struct {
    int  created;        /* widgets built by this render                 */
    int  screen_before;  /* the screen object's serial, either side      */
    int  screen_after;
} render_t;

static render_t render(const char *doc, const char *state, lumilang_report_t *rep)
{
    render_t r;
    r.screen_before = lvmock_serial(lv_screen_active());
    lvmock_trace_reset();
    lvmock_free_measured();
    if (lumilang_render(doc, state, rep) != ESP_OK) {
        /* Named, because "the setup broke" is only useful with the stage in
         * it: this says which of the fixture renders was refused. */
        broke("lumilang_render() refused a document this check depends on - "
              "doc \"%.40s%s\", state \"%.40s%s\". Nothing below this line "
              "means anything.",
              doc, strlen(doc) > 40 ? "..." : "",
              state ? state : "(none)",
              state && strlen(state) > 40 ? "..." : "");
    }
    r.created = lvmock_created();
    r.screen_after = lvmock_serial(lv_screen_active());
    return r;
}

static bool rebuilt(const render_t *r)
{
    return r->created > 0 || r->screen_after != r->screen_before;
}

/* ================================================== the fast path holds === */

static void a_state_only_change_does_not_rebuild_the_tree(void)
{
    lumilang_report_t rep;
    world();
    lumilang_render(DOC, S_A, &rep);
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
    lumilang_render(DOC, S_A, &rep);
    lumilang_render(DOC, S_B, &rep);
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
    lumilang_render(DOC, S_A, &rep);
    start("and moves them back when the state moves back");
    if (lv_obj_has_state(by_id(lv_screen_active(), "btn"), LV_STATE_DISABLED) ||
        lv_bar_get_value(by_id(lv_screen_active(), "bar")) != 40) {
        broke("the state went back and the widgets did not: a patched value "
              "must be able to move in both directions.");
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
    lumilang_render(DOC, S_A, &rep);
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
 * conditional `s` is recorded as one. That was already true when a class was
 * paint alone; UI-19 is why it now has to be tested, because a class carries
 * `w` and a patch that left the old class attached would leave the node the
 * old size - a stale screen rather than a stale colour. @req UI-19 @req DEV-3 */
static void a_conditional_style_class_falls_back_to_a_rebuild(void)
{
    lumilang_report_t rep;
    world();
    lumilang_render(DOC_SCLASS, S_BIG, &rep);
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

static void an_each_changing_length_falls_back_to_a_rebuild(void)
{
    lumilang_report_t rep;
    world();
    lumilang_render(DOC_LIST, L_TWO, &rep);

    render_t r = render(DOC_LIST, L_THREE, &rep);

    start("an `each` array changing length falls back to a rebuild");
    if (!rebuilt(&r)) {
        broke("a list grew from two items to three and the renderer patched "
              "instead of rebuilding: no widget was built and the screen "
              "object is unchanged. A list's items are realised and recycled "
              "outside build(), so a list must take the full rebuild.");
    } else {
        passed();
    }
}

static void a_changed_document_falls_back_to_a_rebuild(void)
{
    lumilang_report_t rep;
    world();
    lumilang_render(DOC, S_A, &rep);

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
 * bound `h` is a VALUE, not a COND: the box is always there, only its size
 * moves, so it takes the same path as the bar and the label above. */
static void assert_height_patches_without_rebuilding(const char *doc, const char *state_a,
                                                      const char *state_b, int32_t want_h,
                                                      const char *start_label)
{
    lumilang_report_t rep;
    world();
    lumilang_render(doc, state_a, &rep);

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

/* The expr arm's own state-key trigger (UI-41): resolve_h() and
 * bound_value() reach it through different code paths (see
 * bound_expr_value()'s own comment, lumilang_internal.h) - a change that only
 * fixed one of them would still show 40 here forever. */
static void an_expr_bound_height_patches_without_rebuilding(void)
{
    assert_height_patches_without_rebuilding(DOC_HEIGHT_EXPR, S_HE_A, S_HE_B, 90,
        "an expr-arm bound height patches without rebuilding");
}

/* Shared by both the `$` and `expr` arm's own "no state value" case: build()
 * and the patch path resolve a bound `h` with separate code (the `$` arm's
 * own comment on resolve_h(), lumilang_build.inc, says why), so an absent/
 * unresolved value is the one place they could disagree about the fallback
 * to `min`. */
static void assert_height_min_fallback_both_times(const char *doc, const char *state,
                                                   int32_t want_min, const char *build_label,
                                                   const char *patch_label, const char *disagree_why)
{
    lumilang_report_t rep;
    world();
    lumilang_render(doc, state, &rep);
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
        "resolve_h() and bound_expr_value() disagreed about the fallback "
        "for an unresolved name in an expr-arm bound height");
}

/* ========================================================================== */

int main(void)
{
    lvmock_pool(POOL_TOTAL, 256);

    printf("DEV-3 — \"updating a subject redraws only the widgets bound to "
           "it\"\n\n");

    a_state_only_change_does_not_rebuild_the_tree();
    a_state_only_change_updates_the_widgets_bound_to_it();
    a_conditional_flipping_falls_back_to_a_rebuild();
    a_conditional_style_class_falls_back_to_a_rebuild();
    an_each_changing_length_falls_back_to_a_rebuild();
    a_changed_document_falls_back_to_a_rebuild();
    a_bound_height_patches_without_rebuilding();
    a_bound_height_with_no_state_value_uses_min_both_times();
    an_expr_bound_height_patches_without_rebuilding();
    an_expr_bound_height_with_no_state_value_uses_min_both_times();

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
