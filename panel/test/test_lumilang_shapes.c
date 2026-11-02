/*
 * UI-59 - a `shapes` group draws its children as one widget, and a state
 * change invalidates only the children it changed.
 *
 *     python3 panel/test/test_lumilang_shapes.py
 *
 * Proves: one widget for the group and none for its 14 cells; a relit run of
 * cells invalidates areas covering those cells and no other, never the whole
 * group, on the fast patch path; a pass clipped to that area draws only them;
 * a scatter of changes stays within LUMILANG_SHAPES_DIRTY areas; an unrelated key
 * invalidates nothing. Harness shared with test_lumilang_repeat.c.
 */
#include <stdio.h>
#include <stdlib.h>
/* Heap bytes asked for and not yet freed: test_lumilang_shapes.py links lvglcmp's counting allocator with --wrap. */
#include "lvglcmp/cmp_heap.h"
#include "lvglcmp/cmp_heap.c"

#include "lumilang_debug.h"
#include "lumilang_ids.h"
#include "lumilang_test_util.h"
#include "lumilang_theme.h"

/* 14 cells, 10 px apart in a 20x140 group: cell i is centred at y = 140 - 10i - 5. */
#define CELL_DOC(LIT) \
    "{\"lumilang\":1,\"classes\":{\"lit\":{\"background-color\":\"ok\"}," \
    "\"dim\":{\"background-color\":\"ok\",\"background-opacity\":25}}," \
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":20,\"height\":140," \
    "\"binding\":{\"level\":{\"$\":\"lvl\"}},\"children\":[" \
    "{\"type\":\"repeat\",\"count\":14,\"children\":[" \
    "{\"type\":\"box\",\"width\":14,\"height\":8," \
    "\"at\":{\"x\":50,\"y\":{\"expr\":\"100 - (i + 0.5) * 100 / 14\"}}," \
    "\"class\":{\"expr\":\"" LIT "\",\"then\":\"lit\",\"else\":\"dim\"}}]}]}]}}"

static const char *DOC_LEVEL = CELL_DOC("level > i");
/* Cell i is lit while bit i of `lvl` is set: any scatter of cells can flip at once. */
static const char *DOC_BITS = CELL_DOC("floor(level / pow(2, i)) % 2 == 1");

static int32_t cell_top(int i) { return 140 - 10 * i - 5 - 4; }
static int32_t cell_bottom(int i) { return cell_top(i) + 7; }

static bool covers_row(const lv_area_t *a, int i)
{
    return a->y1 <= cell_top(i) && a->y2 >= cell_bottom(i);
}

static bool touches_row(const lv_area_t *a, int i)
{
    return a->y1 <= cell_bottom(i) && a->y2 >= cell_top(i);
}

/* Which cells the recorded invalid areas cover; true if one touches a cell outside lo..hi. */
static bool invalidated_cells(bool covered[14], int lo, int hi)
{
    bool stray = false;
    for (int k = 0; k < lvmock_inv_areas(); k++) {
        const lv_area_t *a = lvmock_inv_area(k);
        for (int i = 0; i < 14; i++) {
            if (covers_row(a, i)) covered[i] = true;
            if (touches_row(a, i) && (i < lo || i > hi)) stray = true;
        }
    }
    return stray;
}

static lv_obj_t *meter_laid_out(const char *doc, const char *state)
{
    lumilang_report_t rep;
    world();
    render(doc, state, &rep);
    lv_obj_t *m = by_id(lv_screen_active(), "meter");
    if (m) lv_obj_update_layout(m);
    return m;
}

static void a_group_is_one_widget(void)
{
    lv_obj_t *m = meter_laid_out(DOC_LEVEL, "{\"lvl\":5}");
    start("a `shapes` group of 14 cells builds one widget and none for the cells");
    if (!m) broke("no widget with id 'meter'");
    else if (lvmock_subtree(m) != 1) broke("the group holds %d objects, want 1", lvmock_subtree(m));
    else passed();
    if (!m) return;
    lvmock_fire_draw(m);
    start("and draws all 14 cells itself");
    if (lvmock_rect_draws() != 14) broke("drew %d rectangles, want 14", lvmock_rect_draws());
    else passed();
}

static void a_relit_run_invalidates_only_its_cells(void)
{
    lumilang_report_t rep;
    lv_obj_t *m = meter_laid_out(DOC_LEVEL, "{\"lvl\":5}");
    if (!m) return;
    lvmock_inv_reset();
    render_t r = render(DOC_LEVEL, "{\"lvl\":8}", &rep);
    start("a level change patches the group without a rebuild");
    if (rebuilt(&r)) broke("rebuilt: %d widget(s) built", r.created);
    else passed();

    start("cells 5..7 relight: the invalid areas cover them and no other cell");
    int n = lvmock_inv_areas();
    bool covered[14] = { false }, stray = invalidated_cells(covered, 5, 7);
    if (n == 0 || !covered[5] || !covered[6] || !covered[7] || stray)
        broke("%d area(s); 5/6/7 covered %d/%d/%d; another cell touched: %d",
              n, covered[5], covered[6], covered[7], stray);
    else passed();

    start("never the whole group");
    if (lvmock_inv_wholes()) broke("%d whole-object invalidation(s)", lvmock_inv_wholes());
    else passed();

    start("a pass clipped to those areas redraws only the relit cells");
    int drawn = 0;
    for (int k = 0; k < n; k++) {
        lvmock_fire_draw_clipped(m, lvmock_inv_area(k));
        drawn += lvmock_rect_draws();
    }
    if (drawn != 3) broke("drew %d rectangles, want 3", drawn);
    else passed();
}

static void a_scatter_stays_within_the_area_budget(void)
{
    lumilang_report_t rep;
    lv_obj_t *m = meter_laid_out(DOC_BITS, "{\"lvl\":0}");
    if (!m) return;
    lvmock_inv_reset();
    /* 0b01010101010101: cells 0, 2, 4, ... 12 relight, none adjacent. */
    render(DOC_BITS, "{\"lvl\":5461}", &rep);
    int n = lvmock_inv_areas();
    start("seven scattered cells relight in at most 4 invalid areas");
    if (n < 1 || n > 4) broke("%d area(s)", n);
    else passed();
    start("and between them the areas still cover every relit cell");
    bool all = true;
    for (int i = 0; i < 14; i += 2) {
        bool hit = false;
        for (int k = 0; k < n; k++) hit |= covers_row(lvmock_inv_area(k), i);
        all &= hit;
    }
    if (!all) broke("a relit cell lies outside every invalid area");
    else passed();
}

static void an_unrelated_key_invalidates_nothing(void)
{
    lumilang_report_t rep;
    lv_obj_t *m = meter_laid_out(DOC_LEVEL, "{\"lvl\":5}");
    if (!m) return;
    lvmock_inv_reset();
    render_t r = render(DOC_LEVEL, "{\"lvl\":5,\"noise\":1}", &rep);
    start("a key the group never reads changes nothing on the glass");
    if (rebuilt(&r) || lvmock_inv_areas() || lvmock_inv_wholes())
        broke("rebuilt %d, %d area(s), %d whole", rebuilt(&r), lvmock_inv_areas(), lvmock_inv_wholes());
    else passed();
}

/* A condition that swaps in a class stating `width` resizes the cell, not only repaints it. */
static void a_swapped_class_resizes_its_shape(void)
{
    lumilang_report_t rep;
    const char *doc =
        "{\"lumilang\":1,\"classes\":{\"cell\":{\"width\":14},\"lit\":{\"background-color\":\"ok\"},\"wide\":{\"width\":18}},"
        "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
        "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":20,\"height\":140,\"children\":["
        "{\"type\":\"repeat\",\"count\":14,\"children\":[{\"type\":\"box\",\"height\":8,"
        "\"at\":{\"x\":50,\"y\":{\"expr\":\"100 - (i + 0.5) * 100 / 14\"}},"
        "\"class\":[\"cell\",{\"expr\":\"lvl > i\",\"then\":\"lit\",\"else\":\"wide\"}]}]}]}]}}";
    lv_obj_t *m = meter_laid_out(doc, "{\"lvl\":5}");
    if (!m) return;
    lvmock_inv_reset();
    render(doc, "{\"lvl\":4}", &rep);
    int widest = 0;
    for (int k = 0; k < lvmock_inv_areas(); k++) {
        const lv_area_t *a = lvmock_inv_area(k);
        if (a->x2 - a->x1 + 1 > widest) widest = a->x2 - a->x1 + 1;
    }
    start("cell 4 takes the class stating width 18: its area grows to it");
    if (widest < 18) broke("widest invalid area %d px, want 18", widest);
    else passed();
}

/* The same cells as widgets: an expr condition in a repeat with no `binding` patches in its own instance. */
static void a_widget_condition_reads_its_instance(void)
{
    lumilang_report_t rep;
    const char *doc =
        "{\"lumilang\":1,\"classes\":{\"lit\":{\"background-color\":\"ok\"},\"dim\":{\"background-opacity\":25}},"
        "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"repeat\",\"count\":4,\"children\":["
        "{\"type\":\"box\",\"id\":\"c\",\"class\":{\"expr\":\"lvl > i\",\"then\":\"lit\",\"else\":\"dim\"}}]}]}}";
    world();
    render(doc, "{\"lvl\":4}", &rep);
    render_t r = render(doc, "{\"lvl\":1}", &rep);
    start("a widget's expr class in a bindingless repeat is re-read per instance: cells 1..3 go dim");
    if (!rebuilt(&r)) broke("the patch kept every cell lit");
    else passed();
}

/* Expressions in a group's points and boxes, shared by text and by template. */
#define EXPR_DOC(K) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200," \
    "\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"binding\":{\"yaw\":{\"$\":\"y\"}}," \
    "\"children\":[{\"type\":\"polygon\",\"points\":[[{\"expr\":\"50+25*cos(" K "-yaw)\"},10],[{\"expr\":\"50+25*cos(" K "-yaw)\"},90]," \
    "[{\"expr\":\"50+27*cos(60-yaw)\"},50]]},{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\"," \
    "\"at\":{\"x\":{\"expr\":\"yaw / 4\"},\"y\":50}}]}]}}"

/* @req UI-44 @req DEV-22: replacing a document gives back its compiled expressions, templates and names. */
static void a_replaced_document_gives_back_its_expressions(void)
{
    lumilang_report_t rep;
    int t0, n0, t, n;
    world();
    render("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &rep);
    int p0 = lumilang_expr_pool_debug_count();
    lumilang_expr_debug_counts(&t0, &n0);
    render(EXPR_DOC("58"), "{\"y\":10}", &rep);
    int p1 = lumilang_expr_pool_debug_count();
    lumilang_expr_debug_counts(&t, &n);
    start("one document: two pool entries for three coordinates, one shared template for the cos pair");
    if (p1 - p0 != 2 || t - t0 < 2 || n - n0 != 1) broke("pool %d, templates %d, names %d", p1 - p0, t - t0, n - n0);
    else passed();
    render(EXPR_DOC("61"), "{\"y\":10}", &rep);
    render(EXPR_DOC("58"), "{\"y\":20}", &rep);
    render("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &rep);
    lumilang_expr_debug_counts(&t, &n);
    start("three replacements later, an empty screen holds no entry, template or name");
    if (lumilang_expr_pool_debug_count() != p0 || t != t0 || n != n0)
        broke("pool %d, templates %d, names %d left", lumilang_expr_pool_debug_count() - p0, t - t0, n - n0);
    else passed();
}

/* One polygon stating every default, against the same polygon stating none; `CLS` its class list, `STYLE` its own. */
#define DEF_DOC(CLASSES, SHAPE) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}" CLASSES "},\"root\":{\"type\":\"box\",\"width\":200," \
    "\"height\":200,\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":40,\"height\":100,\"children\":[" SHAPE \
    ",{\"type\":\"repeat\",\"count\":2,\"children\":[" SHAPE "]}]}]}}"
#define STATED "{\"type\":\"box\",\"at\":[50,50],\"width\":\"100%\",\"height\":\"fill\",\"class\":\"c\"}"
#define BARE   "{\"type\":\"box\",\"class\":\"c\"}"

/* The rectangles one draw of the group paints under `state`, as "x1,y1,x2,y2;" each, after a patch to `then` unless NULL. */
static void drawn_boxes(const char *doc, const char *state, const char *then, char *out, size_t cap)
{
    lumilang_report_t rep;
    lv_obj_t *m = meter_laid_out(doc, state);
    *out = '\0';
    if (!m) return;
    if (then) render(doc, then, &rep);
    lvmock_fire_draw(m);
    for (int k = 0, at = 0; k < lvmock_rect_draws() && (size_t) at < cap; k++) {
        const lv_area_t *a = lvmock_rect_draw(k);
        at += snprintf(out + at, cap - (size_t) at, "%d,%d,%d,%d;", (int) a->x1, (int) a->y1, (int) a->x2, (int) a->y2);
    }
}

/* `doc`'s group draws the boxes `want` lists. */
static void draws_as(const char *doc, const char *want, const char *what)
{
    char got[256];
    drawn_boxes(doc, NULL, NULL, got, sizeof got);
    start(what);
    if (!*got || strcmp(got, want)) broke("drew %s, want %s", got, want);
    else passed();
}

/* @req UI-59: a shape stating `at` [50, 50] and a full size draws as one stating nothing; a class or own style that
 * states a size does not take over from a stated "100%". */
static void stated_defaults_draw_as_none(void)
{
    char bare[256];
    drawn_boxes(DEF_DOC("", BARE), NULL, NULL, bare, sizeof bare);
    draws_as(DEF_DOC("", STATED), bare, "defaults stated or not, the same three boxes");
    draws_as(DEF_DOC(",\"narrow\":{\"width\":10}",
                     "{\"type\":\"box\",\"at\":[50,50],\"width\":\"100%\",\"height\":\"100%\",\"class\":\"narrow\"}"),
             bare, "a class stating width 10 leaves the stated 100%: the boxes are the group's width");
    draws_as(DEF_DOC("", "{\"type\":\"box\",\"width\":\"100%\",\"class\":\"c\",\"style\":{\"width\":10}}"), bare,
             "so does an own style stating width 10");
    char narrow[256];
    drawn_boxes(DEF_DOC("", "{\"type\":\"box\",\"class\":\"c\",\"style\":{\"when\":{\"compact\":{\"width\":10},"
                            "\"regular\":{\"width\":10},\"wide\":{\"width\":10}}}}"), NULL, NULL, narrow, sizeof narrow);
    start("a width 10 an own style states under a size class still sizes the box");
    if (!*narrow || !strcmp(narrow, bare)) broke("drew %s, the same as with no width", narrow);
    else passed();
}

/* A box whose `at` and `hidden` read state, with no other expression: kept as a record, evaluated through a stack copy. */
static const char *DOC_REC =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,"
    "\"binding\":{\"py\":{\"$\":\"y\"},\"hide\":{\"$\":\"off\"}},\"children\":["
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":50,\"y\":{\"expr\":\"py\"}},"
    "\"hidden\":{\"expr\":\"hide == 1\"}},"
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":10,\"y\":10}}]}]}}";

static bool one_covers(int32_t y1, int32_t y2)
{
    for (int k = 0; k < lvmock_inv_areas(); k++) {
        const lv_area_t *a = lvmock_inv_area(k);
        if (a->y1 <= y1 && a->y2 >= y2) return true;
    }
    return false;
}

/* @req UI-59: a record that reads state invalidates where it was and where it goes, and nothing when hidden stays hidden. */
static void a_record_that_reads_invalidates_old_and_new(void)
{
    lumilang_report_t rep;
    lv_obj_t *g = meter_laid_out(DOC_REC, "{\"y\":20,\"off\":0}");
    if (!g) { start("the record group builds"); broke("no widget with id 'meter'"); return; }
    lvmock_inv_reset();
    render_t r = render(DOC_REC, "{\"y\":70,\"off\":0}", &rep);
    start("a record's moved box invalidates its old area and its new one, patched");
    if (rebuilt(&r) || !one_covers(16, 23) || !one_covers(66, 73) || lvmock_inv_wholes())
        broke("rebuilt %d; old %d new %d; %d whole", rebuilt(&r), one_covers(16, 23), one_covers(66, 73), lvmock_inv_wholes());
    else passed();
    lvmock_inv_reset();
    render(DOC_REC, "{\"y\":70,\"off\":1}", &rep);
    start("hidden, it invalidates the area it painted");
    if (!one_covers(66, 73)) broke("%d area(s), none over 66..73", lvmock_inv_areas());
    else passed();
    lvmock_fire_draw(g);
    start("and is not drawn: the static box alone");
    if (lvmock_rect_draws() != 1) broke("drew %d rectangles, want 1", lvmock_rect_draws());
    else passed();
    lvmock_inv_reset();
    render(DOC_REC, "{\"y\":40,\"off\":1}", &rep);
    start("hidden and moved, it invalidates nothing");
    if (lvmock_inv_areas() || lvmock_inv_wholes()) broke("%d area(s), %d whole", lvmock_inv_areas(), lvmock_inv_wholes());
    else passed();
    lvmock_inv_reset();
    render(DOC_REC, "{\"y\":40,\"off\":0}", &rep);
    start("shown again, it invalidates where it now is");
    if (!one_covers(36, 43)) broke("%d area(s), none over 36..43", lvmock_inv_areas());
    else passed();
}

/* Every theme colour as it is now, into `rgb`: how many. */
static int theme_rgbs(uint32_t *rgb)
{
    int n = lumilang_theme_count();
    for (int i = 0; i < n; i++) rgb[i] = lumilang_theme_rgb_at(i);
    return n;
}

/* @req UI-11: a theme change recolours a box record in place. */
static void a_box_record_follows_a_theme_change(void)
{
    lv_obj_t *g = meter_laid_out(DOC_REC, "{\"y\":20,\"off\":0}");
    if (!g) return;
    uint32_t from[LUMILANG_THEME_MAX], to[LUMILANG_THEME_MAX];
    lumilang_theme_cfg_t was = *lumilang_theme_cfg();
    int n = theme_rgbs(from);
    lumilang_theme_set(was.direction, was.seed, was.mode == LUMILANG_MODE_LIGHT ? LUMILANG_MODE_DARK : LUMILANG_MODE_LIGHT, was.display,
                    was.palette);
    theme_rgbs(to);
    uint32_t ok_now = lumilang_token("ok").hex;
    lumilang_retheme(from, to, n);
    lvmock_fire_draw(g);
    start("both boxes are drawn in the new theme's `ok`");
    if (lvmock_rect_draws() != 2 || lvmock_rect_bg(0) != ok_now || lvmock_rect_bg(1) != ok_now)
        broke("%d rect(s), %06x %06x, want %06x", lvmock_rect_draws(), (unsigned) lvmock_rect_bg(0), (unsigned) lvmock_rect_bg(1),
              (unsigned) ok_now);
    else passed();
    lumilang_theme_set(was.direction, was.seed, was.mode, was.display, was.palette);
}

/* Five boxes from a repeat, kept as records: `at` reads `i`, `hidden` reads `i` against a bound value. */
static const char *DOC_REP =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":20,\"height\":100,\"binding\":{\"lvl\":{\"$\":\"lvl\"}},\"children\":["
    "{\"type\":\"repeat\",\"count\":5,\"children\":[{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\","
    "\"at\":{\"x\":50,\"y\":{\"expr\":\"10 + i * 20\"}},\"hidden\":{\"expr\":\"lvl <= i\"}}]}]}]}}";

/* Whether the k-th rectangle drawn is centred `pct` percent down a group `h` px high. */
static bool drawn_at(int k, int pct, int h)
{
    const lv_area_t *a = lvmock_rect_draw(k);
    int32_t want = pct * h / 100;
    return a && (a->y1 + a->y2) / 2 >= want - 1 && (a->y1 + a->y2) / 2 <= want + 1;
}

/* Whether the draw painted `n` rectangles, the k-th at row 10 + 20k percent of `h`. */
static bool drawn_rows(int n, int h)
{
    bool at = lvmock_rect_draws() == n;
    for (int k = 0; at && k < n; k++) at = drawn_at(k, 10 + 20 * k, h);
    return at;
}

/* @req UI-59: a repeat's instances kept as records still read their own `i`, at a patch and after a resize. */
static void repeat_records_read_their_instance(void)
{
    lumilang_report_t rep;
    lv_obj_t *m = meter_laid_out(DOC_REP, "{\"lvl\":5}");
    if (!m) { start("the repeat group builds"); broke("no widget with id 'meter'"); return; }
    lvmock_fire_draw(m);
    start("five instances, each at its own i");
    if (!drawn_rows(5, 100)) broke("%d rect(s), or one off its row", lvmock_rect_draws());
    else passed();
    lvmock_inv_reset();
    render(DOC_REP, "{\"lvl\":3}", &rep);
    start("instances 3 and 4 hide: the invalid areas cover their rows, no other");
    bool rows = one_covers(66, 73) && one_covers(86, 93) && !one_covers(6, 13) && !one_covers(26, 33) && !one_covers(46, 53);
    if (!rows) broke("%d area(s)", lvmock_inv_areas());
    else passed();
    lv_obj_set_size(m, 20, 200);
    lv_obj_update_layout(m);
    lvmock_fire_draw(m);
    start("resized to 200 px, the three shown re-place by their own i");
    if (!drawn_rows(3, 200)) broke("%d rect(s), or one off its row", lvmock_rect_draws());
    else passed();
}

/* A polygon whose class a binding picks, beside a box another binding moves: kept as records, both. */
static const char *DOC_INK =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"},\"hot\":{\"stroke-color\":\"ok\"},\"cold\":{\"stroke-color\":\"cool\"}},"
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"binding\":{\"temp\":{\"$\":\"t\"},\"py\":{\"$\":\"y\"},"
    "\"tall\":{\"$\":\"h\"}},\"children\":["
    "{\"type\":\"polygon\",\"width\":20,\"height\":20,\"at\":[20,20],\"points\":[[0,0],[100,0],[100,100]],"
    "\"class\":{\"expr\":\"temp > 5\",\"then\":\"hot\",\"else\":\"cold\"}},"
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":80,\"y\":{\"expr\":\"py\"}}},"
    "{\"type\":\"box\",\"width\":10,\"height\":{\"expr\":\"tall\"},\"class\":\"c\",\"at\":[50,50]}]}]}}";

/* @req UI-59: a record repaints only when what it paints changed, and a side past 16 bits still draws. */
static void records_repaint_only_what_changed(void)
{
    lumilang_report_t rep;
    lv_obj_t *m = meter_laid_out(DOC_INK, "{\"t\":1,\"y\":70,\"h\":10}");
    if (!m) { start("the ink group builds"); broke("no widget with id 'meter'"); return; }
    lvmock_inv_reset();
    render(DOC_INK, "{\"t\":2,\"y\":30,\"h\":10}", &rep);
    start("a moved box and an unchanged class: nothing over the polygon is invalidated");
    bool poly = false;
    for (int k = 0; k < lvmock_inv_areas(); k++) poly |= lvmock_inv_area(k)->x1 < 30 && lvmock_inv_area(k)->y1 < 30;
    if (poly || !one_covers(26, 33)) broke("polygon touched %d; box's new row covered %d", poly, one_covers(26, 33));
    else passed();
    render(DOC_INK, "{\"t\":2,\"y\":30,\"h\":70000}", &rep);
    lvmock_fire_draw(m);
    bool tall = false;
    for (int k = 0; k < lvmock_rect_draws(); k++) tall |= lvmock_rect_draw(k)->y1 <= 0 && lvmock_rect_draw(k)->y2 >= 99;
    start("a box 70,000 px high covers the group, not a 16-bit remainder of it");
    if (!tall) broke("%d rect(s), none over the whole group", lvmock_rect_draws());
    else passed();
}

/* Two instances of one component whose group reads its own param: one compile, a name resolved per scope. */
static const char *DOC_TWO_DOTS =
    "{\"lumilang\":1,\"id\":\"t\",\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"components\":{\"dot\":{\"params\":"
    "{\"x\":50},\"root\":{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":20,\"children\":[{\"type\":\"box\","
    "\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":{\"expr\":\"x\"},\"y\":50}}]}}},\"root\":{\"type\":\"col\","
    "\"children\":[{\"type\":\"dot\",\"id\":\"a\",\"x\":20},{\"type\":\"dot\",\"id\":\"b\",\"x\":80}]}}";

/* The horizontal centre of the one box group `id` draws, or -1. */
static int32_t box_centre_x(const char *id)
{
    lv_obj_t *g = by_id(lv_screen_active(), id);
    if (!g) return -1;
    lvmock_fire_draw(g);
    const lv_area_t *a = lvmock_rect_draws() == 1 ? lvmock_rect_draw(0) : NULL;
    return a ? (a->x1 + a->x2) / 2 : -1;
}

/* @req UI-58 @req UI-84: a name an expression reads resolves in its instance's scope, though both share a compile. */
static void each_instance_reads_its_own_param(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_TWO_DOTS, NULL, &rep);
    lv_obj_update_layout(lv_screen_active());
    int32_t a = box_centre_x("a"), b = box_centre_x("b");   /* an instance's root takes its id */
    start("instance a's box sits at its x 20, b's at its x 80: 60 px apart in groups 100 wide");
    if (a < 0 || b < 0 || b - a < 58 || b - a > 62) broke("a at %d, b at %d", (int) a, (int) b);
    else passed();
}

/* Instances of one component whose boxes read the same text three times and another once. */
static const char *DOC_TWIN_TEXTS =
    "{\"lumilang\":1,\"id\":\"t\",\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"components\":{\"dot\":{\"params\":"
    "{\"x\":50},\"root\":{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":{\"expr\":\"x * 1\"},\"y\":{\"expr\":\"x * 1\"}}},"
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":{\"expr\":\"x * 1\"},\"y\":{\"expr\":\"100 - x\"}}}"
    "]}}},\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"dot\",\"id\":\"a\",\"x\":20},{\"type\":\"dot\",\"id\":\"b\",\"x\":80}]}}";

/* A text read by several template nodes, in several instances, is compiled once; a replaced document gives its
 * compiles back. @req UI-58 @req DEV-22 */
static void one_compile_per_text(void)
{
    lumilang_report_t rep;
    int texts, nodes;
    world();
    render(DOC_TWIN_TEXTS, NULL, &rep);
    lv_obj_update_layout(lv_screen_active());
    lv_obj_t *a = by_id(lv_screen_active(), "a"), *b = by_id(lv_screen_active(), "b");
    if (a) lvmock_fire_draw(a);
    int drawn_a = lvmock_rect_draws();
    if (b) lvmock_fire_draw(b);
    int drawn_b = lvmock_rect_draws();
    lumilang_scope_debug_compiles(&texts, &nodes);
    start("four template nodes read two texts: two compiles, each instance draws both boxes");
    if (texts != 2 || nodes != 4 || drawn_a != 2 || drawn_b != 2)
        broke("%d compiles for %d nodes, a drew %d, b drew %d", texts, nodes, drawn_a, drawn_b);
    else passed();
    render("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &rep);
    lumilang_scope_debug_compiles(&texts, &nodes);
    start("a document with no expression, after it, holds no compile");
    if (texts || nodes) broke("%d compiles, %d nodes left", texts, nodes);
    else passed();
}

/* Two polygons whose corners read `k`: one at rows 10..20 that also reads the device key `t`, one at rows 80..90 hidden
 * while `h` is 1. Seven coordinates read state; button `t1` writes the device key `u`, `t20` writes `t`. */
static const char *DOC_PTS =
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[{\"expr\":\"k + t\"},10],[{\"expr\":\"k + t + 10\"},10],"
    "[{\"expr\":\"k + t + 10\"},20],[{\"expr\":\"k + t\"},20]]},"
    "{\"type\":\"polygon\",\"class\":\"p\",\"hidden\":{\"expr\":\"h == 1\"},\"points\":[[{\"expr\":\"k\"},80],"
    "[{\"expr\":\"k + 10\"},80],[{\"expr\":\"k + 10\"},90]]}]},"
    "{\"type\":\"box\",\"id\":\"t1\",\"width\":20,\"height\":20,\"on\":{\"tap\":{\"set\":{\"u\":1}}}},"
    "{\"type\":\"box\",\"id\":\"t20\",\"width\":20,\"height\":20,\"on\":{\"tap\":{\"set\":{\"t\":20}}}}]}}";

/* Whether one invalidated area covers the inside of the box x1..x2, y1..y2. */
static bool one_covers_box(int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    for (int k = 0; k < lvmock_inv_areas(); k++) {
        const lv_area_t *a = lvmock_inv_area(k);
        if (a->x1 <= x1 && a->x2 >= x2 && a->y1 <= y1 && a->y2 >= y2) return true;
    }
    return false;
}

/* What one patch to `state` cost: state keys looked up past the memo, and point coordinates evaluated. */
static void patch_costs(const char *state, uint32_t *reads, uint32_t *evals, render_t *r)
{
    lumilang_report_t rep;
    uint32_t r0, e0;
    lumilang_eval_debug_counts(&r0, &e0);
    lvmock_inv_reset();
    *r = render(DOC_PTS, state, &rep);
    lumilang_eval_debug_counts(reads, evals);
    *reads -= r0;
    *evals -= e0;
}

/* @req UI-84: a point expression reads a name once a pass through the memo, also while a device-written key is held,
 * and a key the device writes after is read. */
static void point_names_resolve_once_a_pass(void)
{
    uint32_t reads, evals;
    render_t r;
    if (!meter_laid_out(DOC_PTS, "{\"k\":10,\"h\":0}")) return;
    patch_costs("{\"k\":30,\"h\":0}", &reads, &evals, &r);
    start("seven coordinates reading `k` look `k` up once a patch, and the polygon moves");
    if (rebuilt(&r) || evals != 7 || reads > 3 + 3 || !one_covers_box(31, 11, 39, 19))   /* + the group's look at k, t, h */
        broke("rebuilt %d, %u evaluation(s), %u state read(s), moved %d", rebuilt(&r), (unsigned) evals, (unsigned) reads,
              one_covers_box(31, 11, 39, 19));
    else passed();
    lv_obj_t *t1 = by_id(lv_screen_active(), "t1"), *t20 = by_id(lv_screen_active(), "t20");
    if (!t1 || !t20) { start("the buttons build"); broke("no t1 or t20"); return; }
    lvmock_fire(t1, LV_EVENT_CLICKED);
    patch_costs("{\"k\":50,\"h\":0}", &reads, &evals, &r);
    start("with a device-written key held, still once a patch");
    if (rebuilt(&r) || evals != 7 || reads > 3 + 3 || !one_covers_box(51, 11, 59, 19))
        broke("rebuilt %d, %u evaluation(s), %u state read(s), moved %d", rebuilt(&r), (unsigned) evals, (unsigned) reads,
              one_covers_box(51, 11, 59, 19));
    else passed();
    lvmock_inv_reset();
    lvmock_fire(t20, LV_EVENT_CLICKED);
    start("a device key written next, the polygon reads its value");
    if (!one_covers_box(71, 11, 79, 19)) broke("%d area(s), none over 71..79", lvmock_inv_areas());
    else passed();
}

/* @req UI-59: a patch moving a key no shape reads evaluates none of them (#1608). */
static void an_unread_key_reads_no_shape(void)
{
    uint32_t reads, evals;
    render_t r;
    if (!meter_laid_out(DOC_PTS, "{\"k\":10,\"h\":0}")) return;
    patch_costs("{\"k\":10,\"h\":0,\"o\":5}", &reads, &evals, &r);
    start("a patch of a key no shape reads evaluates no coordinate, the group looking once at each key it reads");
    if (rebuilt(&r) || evals != 0 || reads > 3) broke("rebuilt %d, %u evaluation(s), %u state read(s)", rebuilt(&r), (unsigned) evals, (unsigned) reads);
    else passed();
}

/* @req UI-59 @req UI-89: a host global a shape reads is one of its keys: moved, the shape is read again (#1608). */
static const char *DOC_GLOBAL =
    "{\"lumilang\":1,\"globals\":{\"g.time.hour\":12},\"classes\":{\"p\":{\"fill-color\":\"ok\"}},"
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[{\"expr\":\"g.time.hour\"},10],"
    "[{\"expr\":\"g.time.hour + 8\"},10],[{\"expr\":\"g.time.hour\"},20]]}]}]}}";

static void a_moved_global_reads_its_shape(void)
{
    uint32_t r0, e0, reads, evals;
    lumilang_value_set_number("g.time.hour", 10);
    if (!meter_laid_out(DOC_GLOBAL, "{\"o\":1}")) return;
    lvmock_inv_reset();
    lumilang_eval_debug_counts(&r0, &e0);
    lumilang_value_set_number("g.time.hour", 30);
    int r = lumilang_values_apply();
    lumilang_eval_debug_counts(&reads, &evals);
    start("a moved global its polygon reads patches it: the polygon is read again and drawn where it now is");
    if (r != 1 || evals - e0 != 3 || !one_covers_box(31, 11, 37, 19))
        broke("apply %d, %u evaluation(s), covered %d", r, (unsigned) (evals - e0), one_covers_box(31, 11, 37, 19));
    else passed();
}

/* @req UI-59: a hidden shape reads its `hidden` and nothing else; shown, it is read whole and drawn where it now is. */
static void a_hidden_shape_reads_nothing_until_shown(void)
{
    uint32_t reads, evals;
    render_t r;
    if (!meter_laid_out(DOC_PTS, "{\"k\":10,\"h\":1}")) return;
    patch_costs("{\"k\":30,\"h\":1}", &reads, &evals, &r);
    start("hidden, its three coordinates are not evaluated");
    if (rebuilt(&r) || evals != 4) broke("rebuilt %d, %u evaluation(s), want 4", rebuilt(&r), (unsigned) evals);
    else passed();
    patch_costs("{\"k\":40,\"h\":1}", &reads, &evals, &r);
    patch_costs("{\"k\":40,\"h\":0}", &reads, &evals, &r);
    start("shown, it is evaluated and invalidates where it now is, the shape whose keys stayed not read (#1608)");
    if (rebuilt(&r) || evals != 3 || !one_covers_box(41, 81, 49, 89))
        broke("rebuilt %d, %u evaluation(s), covered %d", rebuilt(&r), (unsigned) evals, one_covers_box(41, 81, 49, 89));
    else passed();
}

/* A box whose `width` reads state and whose `y` reads `tick`: at 100 ms it jumps from 20 % to 70 %. */
static const char *DOC_TICK =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"box\",\"class\":\"c\",\"width\":{\"expr\":\"w\"},\"height\":10,"
    "\"at\":{\"x\":50,\"y\":{\"expr\":\"tick >= 100 ? 70 : 20\"}}}]}]}}";

/* One frame at `ms`: the group's frame callback, then the refresh start that re-reads it; state keys read past the memo. */
static uint32_t tick_frame(uint32_t ms)
{
    uint32_t r0, r1, e;
    lvmock_tick(ms);
    lvmock_inv_reset();
    lumilang_eval_debug_counts(&r0, &e);
    lvmock_anim_frame();
    lv_mock_refr();
    lumilang_eval_debug_counts(&r1, &e);
    return r1 - r0;
}

/* @req UI-59: a frame re-reads only the sides `tick` feeds: a box's `y` moves it, its state-read `width` is its box's. */
static void a_frame_reads_only_what_tick_feeds(void)
{
    lumilang_report_t rep;
    lvmock_tick(0);
    if (!meter_laid_out(DOC_TICK, "{\"w\":10}")) { start("the tick group builds"); broke("no widget with id 'meter'"); return; }
    uint32_t reads = tick_frame(200);
    start("a frame moves the box from y 20 % to 70 % and reads no state key");
    if (reads || !one_covers_box(46, 16, 53, 23) || !one_covers_box(46, 66, 53, 73))
        broke("%u state read(s); old covered %d, new %d", (unsigned) reads, one_covers_box(46, 16, 53, 23), one_covers_box(46, 66, 53, 73));
    else passed();
    reads = tick_frame(233);
    start("a frame that lands it on the same pixels invalidates nothing");
    if (reads || lvmock_inv_areas() || lvmock_inv_wholes()) broke("%u read(s), %d area(s)", (unsigned) reads, lvmock_inv_areas());
    else passed();
    lvmock_inv_reset();
    render(DOC_TICK, "{\"w\":20}", &rep);
    start("a patch still re-reads the width: the box widens to 20 px where it stands, repainting the sides it gained");
    if (!one_covers_box(41, 66, 46, 73) || !one_covers_box(53, 66, 58, 73))
        broke("%d area(s), not over both 41..46 and 53..58 x 66..73", lvmock_inv_areas());
    else passed();
    reads = tick_frame(266);
    start("and the next frame keeps that width");
    if (reads || lvmock_inv_areas()) broke("%u read(s), %d area(s)", (unsigned) reads, lvmock_inv_areas());
    else passed();
}

/* `width` reads `tick` (10 px, then 30 px at 100 ms), `y` reads state; `hidden` reads `tick` too (shown at 300 ms), and
 * the gradient keeps the box a shape_t, whose box a hidden read skips. */
static const char *DOC_TICK_SIDE =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"},\"g\":{\"background-color\":\"ok\",\"gradient-to\":\"danger\"}},"
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"box\",\"class\":\"c\",\"width\":{\"expr\":\"tick >= 100 ? 30 : 10\"},\"height\":10,\"at\":{\"x\":50,\"y\":{\"expr\":\"y\"}}},"
    "{\"type\":\"box\",\"class\":\"g\",\"hidden\":{\"expr\":\"tick < 300\"},\"width\":{\"expr\":\"w\"},\"height\":10,\"at\":[50,80]}]}]}}";

/* @req UI-59: a side that reads `tick` is read on a frame; a hidden shape shown by `tick` reads its box whole. */
static void a_frame_reads_a_ticking_side_and_a_shown_box(void)
{
    lumilang_report_t rep;
    lvmock_tick(0);
    if (!meter_laid_out(DOC_TICK_SIDE, "{\"y\":20,\"w\":10}")) { start("the tick group builds"); broke("no widget with id 'meter'"); return; }
    tick_frame(200);
    start("a frame widens the box whose width reads `tick` from 10 to 30 px");
    if (!one_covers_box(36, 16, 63, 23)) broke("%d area(s), none over 36..63 x 16..23", lvmock_inv_areas());
    else passed();
    render(DOC_TICK_SIDE, "{\"y\":20,\"w\":40}", &rep);
    tick_frame(400);
    start("a box hidden through a patch of its width shows at that width on the frame `tick` shows it");
    if (!one_covers_box(31, 76, 68, 83)) broke("%d area(s), none over 31..68 x 76..83", lvmock_inv_areas());
    else passed();
}

/* Polygon A's class reads `v`, B's reads `k` past 50; both points read `k`. */
static const char *DOC_PICKS =
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"},\"q\":{\"fill-color\":\"danger\"}},"
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"polygon\",\"class\":[\"p\",{\"expr\":\"v == 1\",\"then\":\"q\"}],"
    "\"points\":[[{\"expr\":\"k\"},10],[{\"expr\":\"k + 10\"},10],[{\"expr\":\"k + 10\"},20]]},"
    "{\"type\":\"polygon\",\"class\":[\"p\",{\"expr\":\"k > 50\",\"then\":\"q\"}],"
    "\"points\":[[{\"expr\":\"k\"},80],[{\"expr\":\"k + 10\"},80],[{\"expr\":\"k + 10\"},90]]}]}]}}";

static uint32_t picks_patch(const char *state, render_t *r)
{
    lumilang_report_t rep;
    uint32_t c0 = lumilang_class_debug_count();
    lvmock_inv_reset();
    *r = render(DOC_PICKS, state, &rep);
    return lumilang_class_debug_count() - c0;
}

/* @req UI-59: a patch resolves a shape's conditional class again only when a key it read moved and a condition took
 * another branch (#1648); the shape still moves. */
static void a_class_resolves_only_when_a_branch_moves(void)
{
    render_t r;
    if (!meter_laid_out(DOC_PICKS, "{\"k\":10,\"v\":0}")) return;
    uint32_t n = picks_patch("{\"k\":30,\"v\":0}", &r);
    start("`k` moving within one branch resolves no class, and both polygons move");
    if (rebuilt(&r) || n != 0 || !one_covers_box(31, 11, 39, 19) || !one_covers_box(31, 81, 39, 89))
        broke("rebuilt %d, %u class resolution(s), moved %d %d", rebuilt(&r), (unsigned) n,
              one_covers_box(31, 11, 39, 19), one_covers_box(31, 81, 39, 89));
    else passed();
    n = picks_patch("{\"k\":60,\"v\":0}", &r);
    start("`k` past 50 resolves the one class that reads it");
    if (rebuilt(&r) || n != 1) broke("rebuilt %d, %u class resolution(s), want 1", rebuilt(&r), (unsigned) n);
    else passed();
    n = picks_patch("{\"k\":60,\"v\":1}", &r);
    start("`v` resolves the class that reads it, and its polygon is repainted where it stands");
    if (rebuilt(&r) || n != 1 || !one_covers_box(61, 11, 69, 19))
        broke("rebuilt %d, %u class resolution(s), covered %d", rebuilt(&r), (unsigned) n, one_covers_box(61, 11, 69, 19));
    else passed();
}

extern bool luminode_pack_points;

/* 16 polygons of one template, kept as records (packed points), their class or `hidden` read from `v`; a class
 * stating a width (EXTRA) makes reading a box walk a shape's classes. */
#define REPEAT_DOC(EXTRA, SHAPE) \
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"},\"q\":{\"fill-color\":\"danger\"}" EXTRA "}," \
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[" \
    "{\"type\":\"repeat\",\"count\":16,\"children\":[{\"type\":\"polygon\",\"points\":[[45,5],[55,5],[50,15]]," \
    "\"rotate\":{\"expr\":\"i * 22.5\"}," SHAPE "}]}]}]}}"

static uint32_t resolves(const char *doc, const char *state)
{
    lumilang_report_t report;
    uint32_t before = lumilang_class_debug_count();
    render(doc, state, &report);
    return lumilang_class_debug_count() - before;
}

/* @req UI-59: a repeat's instances taking the same branches of their template's class paint from one resolution, and
 * a record only `hidden` reads keeps its box through a patch. */
static void repeat_instances_share_a_resolution(void)
{
    static const char *picked = REPEAT_DOC("", "\"class\":[\"p\",{\"expr\":\"v > i\",\"then\":\"q\"}]");
    static const char *hidden = REPEAT_DOC(",\"w\":{\"width\":10}", "\"class\":\"p\",\"hidden\":{\"expr\":\"i >= v\"}");
    luminode_pack_points = true;
    world();
    uint32_t built = resolves(picked, "{\"v\":8}");
    start("16 instances in two branches resolve their class at most once a branch and a pass");
    /* the build and the layouts after it are three passes, each resolving a branch once; one per instance was 34 */
    if (built > 6) broke("%u class resolution(s), want at most 6", (unsigned) built);
    else passed();
    lv_obj_t *meter = by_id(lv_screen_active(), "meter");
    if (meter) lv_obj_update_layout(meter);
    uint32_t patched = resolves(picked, "{\"v\":16}");
    start("eight instances flipping to one branch resolve it once");
    if (patched > 1) broke("%u class resolution(s), want at most 1", (unsigned) patched);
    else passed();
    if (!meter_laid_out(hidden, "{\"v\":16}")) { luminode_pack_points = false; return; }
    patched = resolves(hidden, "{\"v\":4}");
    start("twelve records hidden by `v` read no box, so walk no class");
    if (patched) broke("%u class resolution(s), want 0", (unsigned) patched);
    else passed();
    luminode_pack_points = false;
}

/* A shape whose class flips with `v` between "lit" and "dim", 200 unused classes before them (`late`) or after them. */
static char *many_classes(bool late)
{
    size_t cap = 200 * 48 + 1024;
    char *d = malloc(cap), *p = d;
    p += sprintf(p, "{\"lumilang\":1,\"classes\":{");
    if (!late) p += sprintf(p, "\"lit\":{\"fill-color\":\"ok\"},\"dim\":{\"fill-color\":\"danger\"},");
    for (int class_index = 0; class_index < 200; class_index++) p += sprintf(p, "\"u%d\":{\"fill-color\":\"fg\"},", class_index);
    if (late) p += sprintf(p, "\"lit\":{\"fill-color\":\"ok\"},\"dim\":{\"fill-color\":\"danger\"},");
    p[-1] = '}';
    sprintf(p, ",\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
               "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
               "{\"type\":\"polygon\",\"class\":{\"expr\":\"v == 1\",\"then\":\"lit\",\"else\":\"dim\"},"
               "\"points\":[[10,10],[20,10],[20,20]]}]}]}}");
    return d;
}

/* Members compared resolving the flipped class of many_classes(late). */
static uint32_t flip_probes(bool late)
{
    lumilang_report_t rep;
    char *d = many_classes(late);
    if (!meter_laid_out(d, "{\"v\":0}")) { free(d); return UINT32_MAX; }
    uint32_t p0 = lumilang_class_debug_probes();
    render(d, "{\"v\":1}", &rep);
    uint32_t n = lumilang_class_debug_probes() - p0;
    free(d);
    return n;
}

/* @req UI-8: finding a class costs the same wherever the document's table states it (#1647). */
static void a_class_costs_the_same_anywhere_in_the_table(void)
{
    uint32_t early = flip_probes(false), late = flip_probes(true);
    start("a class flipped after 200 others compares as few names as one stated first");
    if (late > early + 4 || late > 16) broke("%u names compared stated last, %u stated first", (unsigned) late, (unsigned) early);
    else passed();
}

/* The border a label shows whose class `name` sets 3 (else "calm", 1), behind `pad` unused classes: 32 or more make
 * the table indexed. -1 when it is not built. */
static int32_t class_border(const char *name, int pad, const char *form)
{
    static char doc[4096];
    lumilang_report_t rep;
    int at = snprintf(doc, sizeof doc, "{\"lumilang\":1,\"classes\":{");
    for (int class_index = 0; class_index < pad; class_index++) at += snprintf(doc + at, sizeof doc - (size_t) at, "\"u%d\":{\"border-width\":2},", class_index);
    char cls[96];
    snprintf(cls, sizeof cls, form, name);
    snprintf(doc + at, sizeof doc - (size_t) at, "\"%s\":{\"border-width\":3},\"calm\":{\"border-width\":1}},"
             "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"id\":\"tag\",\"text\":\"P1\",\"class\":%s}]}}",
             name, cls);
    world();
    render(doc, "{\"level\":1}", &rep);
    lv_obj_t *o = by_id(lv_screen_active(), "tag");
    return o ? lv_obj_get_style_border_width(o, 0) : -1;
}

/* Whether vocabulary word `w` is a name a class may take (lumilang.schema.json $defs/name). */
static bool class_name_ok(const char *w)
{
    return w && *w && strlen(w) <= 32 && w[0] >= 'a' && w[0] <= 'z'
        && strspn(w, "abcdefghijklmnopqrstuvwxyz0123456789_.") == strlen(w) && strcmp(w, "calm");
}

/* How many word-named classes in `form`, behind `pad` others, did not apply; the first 12 named into `names`. */
static int words_missed(int pad, const char *form, int *words, char *names, size_t size)
{
    int missed = 0;
    *words = 0;
    for (int id = LUMIVV_FREE + 1; id < LUMIVV_PX; id++) {
        const char *w = lumilang_value_name(id);
        if (!class_name_ok(w)) continue;
        (*words)++;
        if (class_border(w, pad, form) != 3 && missed++ < 12)
            snprintf(names + strlen(names), size - strlen(names), " %s", w);
    }
    return missed;
}

/* @req UI-8: a class named like a vocabulary word (`warn`, `title`, `fill`) applies as any other name does (#3103). */
static void a_class_named_like_a_word_applies(void)
{
    static const struct { const char *form, *says; } forms[] = {
        {"{\"$\":\"level\",\"gt\":0,\"then\":\"%s\",\"else\":\"calm\"}", "as a condition's `then`"},
        {"[{\"$\":\"level\",\"gt\":0,\"then\":\"%s\",\"else\":\"calm\"}]", "as a condition in a list"},
        {"{\"expr\":\"level > 0\",\"then\":\"%s\",\"else\":\"calm\"}", "as an expression's `then`"},
        {"\"%s\"", "as a plain name"},
    };
    static char says[sizeof forms / sizeof *forms][2][96];
    for (unsigned f = 0; f < sizeof forms / sizeof *forms; f++)
        for (int pad = 0; pad <= 40; pad += 40) {
            int words;
            char names[256] = "";
            int missed = words_missed(pad, forms[f].form, &words, names, sizeof names);
            snprintf(says[f][pad > 0], sizeof says[f][0], "every vocabulary word names a class %s%s", forms[f].says,
                     pad ? ", 40 classes before it (indexed)" : "");
            start(says[f][pad > 0]);
            if (class_border("alarm", pad, forms[f].form) != 3) broke("the reference class `alarm` did not apply");
            else if (missed || !words) broke("%d of %d word-named classes not applied:%s", missed, words, names);
            else passed();
        }
}

/* A group of `n` triangles, each a coordinate of its own: n distinct pool entries. */
static char *many_points(int n)
{
    char *d = malloc((size_t) n * 96 + 512), *p = d;
    p += sprintf(p, "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,"
                    "\"height\":200,\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[");
    for (int i = 0; i < n; i++)
        p += sprintf(p, "%s{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[{\"expr\":\"k + %d\"},10],[20,10],[20,20]]}",
                     i ? "," : "", i);
    sprintf(p, "]}]}}");
    return d;
}

/* `n` triangles reading `k`, the first half turned by 30 degrees and the rest not turned. */
static char *turned_points(int n)
{
    char *d = malloc((size_t) n * 112 + 512), *p = d;
    p += sprintf(p, "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,"
                    "\"height\":200,\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[");
    for (int i = 0; i < n; i++)
        p += sprintf(p, "%s{\"type\":\"polygon\",\"class\":\"p\",%s\"points\":[[{\"expr\":\"k + %d\"},10],[20,10],[20,20]]}",
                     i ? "," : "", i < n / 2 ? "\"rotate\":30," : "", i);
    sprintf(p, "]}]}}");
    return d;
}

/* @req UI-42: a patch turns 100 shapes by one angle and leaves 100 unturned with one cos and one sin at most, not 200. */
static void a_shared_turn_is_computed_once(void)
{
    lumilang_report_t rep;
    char *d = turned_points(200);
    world();
    render(d, "{\"k\":1}", &rep);
    uint32_t r0 = lumilang_expr_debug_trig_runs();
    render(d, "{\"k\":2}", &rep);
    uint32_t n = lumilang_expr_debug_trig_runs() - r0;
    world();
    free(d);
    start("200 shapes, half turned by 30 degrees, compute the turn's cos and sin at most once a patch");
    if (n > 2) broke("%u computed", (unsigned) n);
    else passed();
}

/* @req UI-59: 32 turned records (packed points, 64 cos and sin keys, past the trig memo's 16) drawn in four bands
 * project once, so the later bands compute no turn (#3205). Written out: a repeat of them is a template, which
 * the panel's frame places once a refresh (lvmock places every band). */
static void turned_records_project_once(void)
{
    static char doc[4096];
    int at = snprintf(doc, sizeof doc, "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"}},\"root\":{\"type\":\"box\","
                      "\"width\":200,\"height\":200,\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[");
    for (int outer = 0; outer < 16; outer++)
        for (int inner = 0; inner < 2; inner++)
            at += snprintf(doc + at, sizeof doc - (size_t) at, "%s{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[45,5],[55,5],[50,15]],"
                           "\"rotate\":%g}", outer || inner ? "," : "", outer * 22.5 + inner * 7.3);
    snprintf(doc + at, sizeof doc - (size_t) at, "]}]}}");
    luminode_pack_points = true;
    lv_obj_t *meter = meter_laid_out(doc, "{}");
    luminode_pack_points = false;
    if (!meter) { start("32 turned records project once over four bands"); broke("no group"); return; }
    lvmock_fire_draw(meter);
    uint32_t runs_before = lumilang_expr_debug_trig_runs();
    for (int band = 0; band < 4; band++) {
        lv_area_t clip = { 0, band * 50, 199, band * 50 + 49 };
        lvmock_fire_draw_clipped(meter, &clip);
    }
    uint32_t computed = lumilang_expr_debug_trig_runs() - runs_before;
    world();
    start("32 turned records drawn again in four bands compute no turn");
    if (computed) broke("%u cos or sin computed", (unsigned) computed);
    else passed();
}

/* Pool entries compared building many_points(n), per coordinate. */
static double pool_probes(int n)
{
    lumilang_report_t rep;
    char *d = many_points(n);
    uint32_t p0 = lumilang_expr_pool_debug_probes();
    world();
    render(d, "{\"k\":1}", &rep);
    uint32_t got = lumilang_expr_pool_debug_probes() - p0;
    world();
    free(d);
    return (double) got / n;
}

/* @req UI-44: interning a point expression costs the same however many the pool holds (#1649). */
static void a_pool_lookup_does_not_grow_with_the_pool(void)
{
    double small = pool_probes(64), large = pool_probes(1000);
    start("1000 distinct coordinates compare about as many pool entries each as 64 do");
    if (large > small + 2 || large > 8) broke("%.1f entries compared each for 1000, %.1f for 64", large, small);
    else passed();
}

/* @req UI-84: a patch parses the number a key holds once, however many coordinates read it. */
static void a_patched_number_is_parsed_once(void)
{
    lumilang_report_t rep;
    char *d = many_points(200);
    world();
    render(d, "{\"k\":1.5}", &rep);
    uint32_t p0 = lumilang_eval_debug_parses();
    render(d, "{\"k\":2.5}", &rep);
    uint32_t n = lumilang_eval_debug_parses() - p0;
    world();
    free(d);
    start("200 coordinates reading `k` parse its new value a handful of times, not once each");
    if (n > 8) broke("%u parses", (unsigned) n);
    else passed();
}

/* A group of 60x60 px holding `kids`, its boxes 10 px square in class c; `lvl` hides by a bound value. */
#define GRID_DOC(KIDS) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":60,\"height\":60,\"binding\":{\"lvl\":{\"$\":\"lvl\"}},\"children\":[" KIDS "]}]}}"
#define CELL(X, Y, ROW) "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":" X ",\"y\":" Y "}," \
    "\"hidden\":{\"expr\":\"lvl <= " ROW "\"}}"
static const char *DOC_NESTED = GRID_DOC("{\"type\":\"repeat\",\"count\":2,\"as\":\"row\",\"children\":["
    "{\"type\":\"repeat\",\"count\":4,\"children\":[" CELL("{\"expr\":\"(i + 0.5) * 100 / total\"}",
    "{\"expr\":\"(row + 0.5) * 100 / row_total\"}", "row") "]}]}");
static const char *DOC_WRITTEN = GRID_DOC(
    CELL("12.5", "25", "0") "," CELL("37.5", "25", "0") "," CELL("62.5", "25", "0") "," CELL("87.5", "25", "0") ","
    CELL("12.5", "75", "1") "," CELL("37.5", "75", "1") "," CELL("62.5", "75", "1") "," CELL("87.5", "75", "1"));

/* @req UI-59: a repeat nested in a repeat draws its written-out grid, `at` and `hidden` reading the outer index by `as`. */
static void a_nested_repeat_draws_its_grid(void)
{
    char nested[512], written[512];
    drawn_boxes(DOC_NESTED, "{\"lvl\":2}", NULL, nested, sizeof nested);
    drawn_boxes(DOC_WRITTEN, "{\"lvl\":2}", NULL, written, sizeof written);
    start("a 2x4 nested grid draws the 8 boxes written out draws, where it draws them");
    if (lvmock_rect_draws() != 8 || strcmp(nested, written)) broke("nested %s, written out %s", nested, written);
    else passed();
    drawn_boxes(DOC_NESTED, "{\"lvl\":2}", "{\"lvl\":1}", nested, sizeof nested);
    drawn_boxes(DOC_WRITTEN, "{\"lvl\":2}", "{\"lvl\":1}", written, sizeof written);
    start("a patch hiding row 1 leaves the 4 boxes of row 0, as written out");
    if (lvmock_rect_draws() != 4 || strcmp(nested, written)) broke("nested %s, written out %s", nested, written);
    else passed();
}

/* Line k runs from (x0 + 20k, 10) to (x0 + 20k + 5, 50); in the repeat, its y is `10 + 40 * i`, `i` the point. */
#define LINE_AS(X, Y0, Y1) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[{\"expr\":\"" X "\"}," Y0 "]," \
    "[{\"expr\":\"" X " + 5\"}," Y1 "]]}"
#define LINES_DOC(KIDS) \
    "{\"lumilang\":1,\"classes\":{\"l\":{\"stroke-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200," \
    "\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[" KIDS "]}]}}"
#define LINE_Y "{\"expr\":\"10 + 40 * i\"}"
static const char *DOC_LINES_AS = LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":["
    LINE_AS("x0 + 20 * k", LINE_Y, LINE_Y) "]}");
static const char *DOC_LINES_WRITTEN = LINES_DOC(LINE_AS("x0", "10", "50") "," LINE_AS("x0 + 20", "10", "50") ","
    LINE_AS("x0 + 40", "10", "50") "," LINE_AS("x0 + 60", "10", "50"));

/* The segments the group strokes as "x1,y1,x2,y2;" each, into `out`; how many. */
static int stroked_segments(char *out, size_t cap)
{
    lv_obj_t *group = by_id(lv_screen_active(), "meter");
    *out = '\0';
    if (!group) return -1;
    lv_obj_update_layout(group);
    lvmock_fire_draw(group);
    for (int segment = 0, written = 0; segment < lvmock_line_draws() && (size_t) written < cap; segment++) {
        const lv_draw_line_dsc_t *line = lvmock_line_draw(segment);
        written += snprintf(out + written, cap - (size_t) written, "%g,%g,%g,%g;", (double) line->p1.x,
                            (double) line->p1.y, (double) line->p2.x, (double) line->p2.y);
    }
    return lvmock_line_draws();
}

/* `doc` built at x0 10 into `fresh`, then patched to x0 12 into `patched`; how many it strokes, or -1 if the patch rebuilt. */
static int lines_fresh_then_patched(const char *doc, char *fresh, char *patched, size_t cap)
{
    lumilang_report_t report;
    world();
    render(doc, "{\"x0\":10}", &report);
    int drawn = stroked_segments(fresh, cap);
    render_t patch = render(doc, "{\"x0\":12}", &report);
    return stroked_segments(patched, cap) == drawn && !rebuilt(&patch) ? drawn : -1;
}

/* @req UI-59 @req UI-43: a flat repeat's `as` reads the instance in `points`, `i` the point (#3299). */
static void points_read_a_flat_repeats_as(void)
{
    char as[512], as_patched[512], written[512], written_patched[512];
    int drawn = lines_fresh_then_patched(DOC_LINES_AS, as, as_patched, sizeof as);
    lines_fresh_then_patched(DOC_LINES_WRITTEN, written, written_patched, sizeof written);
    start("4 lines whose points read the repeat's `as` draw the 4 lines written out, each where it is written");
    if (drawn != 4 || strcmp(as, written)) broke("%d drawn: %s, written out %s", drawn, as, written);
    else passed();
    start("a patch moving `x0`, not a rebuild, moves them as it moves the lines written out");
    if (drawn != 4 || strcmp(as_patched, written_patched)) broke("%d drawn: %s, written out %s", drawn, as_patched, written_patched);
    else passed();
}

#define KEPT_LINES(COUNT, X) LINES_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[" \
    LINE_AS(X, LINE_Y, LINE_Y) "]}")

/* `doc`'s strokes into `out`, at 100 px and again at 60 px; how many at 100 px. */
static int strokes_then_resized(const char *doc, const char *state, char *out, char *resized, size_t cap)
{
    lumilang_report_t report;
    world();
    render(doc, state, &report);
    int drawn = stroked_segments(out, cap);
    lv_obj_t *group = by_id(lv_screen_active(), "meter");
    if (group) lv_obj_set_size(group, 60, 60);
    stroked_segments(resized, cap);
    return drawn;
}

#define DOTS_DOC(KIDS) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200," \
    "\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[" KIDS "]}]}}"
#define DOT(X, HIDE) "{\"type\":\"box\",\"class\":\"c\",\"width\":\"8%\",\"height\":\"8%\",\"at\":{\"x\":{\"expr\":\"" X "\"},\"y\":40}" HIDE "}"
#define DOTS(COUNT, X, HIDE) DOTS_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"children\":[" DOT(X, HIDE) "]}")
#define HIDE_ODD ",\"hidden\":{\"expr\":\"i % 2 == 1\"}"
#define HIDE_AT(INDEX) ",\"hidden\":{\"expr\":\"" INDEX " % 2 == 1\"}"
#define EVEN(N) "10 + 5 * " N
#define UNEVEN(N) "50 + 40 * cos(" N " * 50)"

/* The boxes `doc`'s group draws into `out`, and resized to 60 px into `resized`. */
static void boxes_then_resized(const char *doc, char *out, char *resized, size_t cap)
{
    drawn_boxes(doc, NULL, NULL, out, cap);
    lv_obj_t *group = by_id(lv_screen_active(), "meter");
    *resized = '\0';
    if (!group) return;
    lv_obj_set_size(group, 60, 60);
    lv_obj_update_layout(group);
    lvmock_fire_draw(group);
    for (int draw = 0, at = 0; draw < lvmock_rect_draws() && (size_t) at < cap; draw++) {
        const lv_area_t *area = lvmock_rect_draw(draw);
        at += snprintf(resized + at, cap - (size_t) at, "%d,%d,%d,%d;", (int) area->x1, (int) area->y1, (int) area->x2, (int) area->y2);
    }
}

/* Heap bytes `doc` holds once built and laid out, beyond the empty world. */
static long built_bytes(const char *doc)
{
    lumilang_report_t report;
    cmp_heap_t heap;
    world();
    cmp_heap_read(&heap);
    long before = (long) heap.live;
    render(doc, "{}", &report);
    lv_obj_t *group = by_id(lv_screen_active(), "meter");
    if (group) lv_obj_update_layout(group);
    cmp_heap_read(&heap);
    long held = (long) heap.live - before;
    world();
    return held;
}

/* @req UI-59 @req UI-43: points reading only the repeat's `as` are kept as records, 4 B a point (#3303), drawing the
 * lines written out, after a resize too; a point off the hundredths grid keeps the whole shape and draws the same. */
static void points_of_the_index_alone_are_records(void)
{
    char kept[512], kept_resized[512], written[512], written_resized[512];
    int drawn = strokes_then_resized(KEPT_LINES("4", "10 + 20 * k"), "{}", kept, kept_resized, sizeof kept);
    strokes_then_resized(DOC_LINES_WRITTEN, "{\"x0\":10}", written, written_resized, sizeof written);
    start("4 lines whose points read only `as` draw the lines written out, and again resized");
    if (drawn != 4 || strcmp(kept, written) || strcmp(kept_resized, written_resized))
        broke("%d drawn: %s | %s, written out %s | %s", drawn, kept, kept_resized, written, written_resized);
    else passed();
    long per_instance = (built_bytes(KEPT_LINES("12", "10 + 20 * k")) - built_bytes(KEPT_LINES("4", "10 + 20 * k"))) / 8;
    start("such a line holds under 64 B of heap an instance on the host (a shape_t and its line_draw_t: 290)");
    if (per_instance >= 64) broke("%ld B an instance", per_instance);
    else passed();
    char off[512], off_resized[512];
    drawn = strokes_then_resized(KEPT_LINES("4", "10.004 + 20 * k"), "{}", off, off_resized, sizeof off);
    start("off the hundredths grid, the lines still draw (the shape is kept whole)");
    if (drawn != 4) broke("%d drawn", drawn);
    else passed();
}

/* Line k from (X0 + 8k, Y) to (X1 + 8k, Y), Y = `20 + 30 * i + z`: its x reads only `as`, its y a key. */
#define MIXED_Y "{\"expr\":\"20 + 30 * i + z\"}"
#define MIXED_LINES(COUNT) LINES_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[{\"type\":\"line\"," \
    "\"class\":\"l\",\"points\":[[{\"expr\":\"10 + 8 * k\"}," MIXED_Y "],[{\"expr\":\"15 + 8 * k\"}," MIXED_Y "]]}]}")
#define MIXED_AT(X0, X1) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[" X0 "," MIXED_Y "],[" X1 "," MIXED_Y "]]}"
#define MIXED_WRITTEN LINES_DOC(MIXED_AT("10", "15") "," MIXED_AT("18", "23") "," MIXED_AT("26", "31") "," MIXED_AT("34", "39"))

/* `doc` built at z 0 into `fresh`, then patched to z 7 into `patched`; the point expressions the patch ran, -1 if it rebuilt. */
static long mixed_fresh_then_patched(const char *doc, char *fresh, char *patched, size_t cap)
{
    lumilang_report_t report;
    uint32_t reads, before, after;
    world();
    render(doc, "{\"z\":0}", &report);
    stroked_segments(fresh, cap);
    lumilang_eval_debug_counts(&reads, &before);
    render_t patch = render(doc, "{\"z\":7}", &report);
    lumilang_eval_debug_counts(&reads, &after);
    stroked_segments(patched, cap);
    return rebuilt(&patch) ? -1 : (long) (after - before);
}

/* @req UI-59 @req UI-43: a repeat's line keeps the point expressions that read state and drops those that read only `as`:
 * 4 lines draw and patch as their lines written out, a patch runs the 8 y expressions and not the 8 x, and each holds less. */
static void a_line_keeps_only_the_points_that_read(void)
{
    char mixed[512], mixed_patched[512], written[512], written_patched[512];
    long evaluated = mixed_fresh_then_patched(MIXED_LINES("4"), mixed, mixed_patched, sizeof mixed);
    long written_evaluated = mixed_fresh_then_patched(MIXED_WRITTEN, written, written_patched, sizeof written);
    start("4 lines whose x reads only `as` and y a key draw the lines written out, fresh and patched");
    if (!*mixed || strcmp(mixed, written) || strcmp(mixed_patched, written_patched))
        broke("%s | %s, written out %s | %s", mixed, mixed_patched, written, written_patched);
    else passed();
    start("and a patch runs the 8 expressions that read a key, as the lines written out do, not the 8 that read `as`");
    if (evaluated != written_evaluated || evaluated != 8) broke("%ld run, written out %ld", evaluated, written_evaluated);
    else passed();
    long per_instance = (built_bytes(MIXED_LINES("12")) - built_bytes(MIXED_LINES("4"))) / 8;
    start("and each holds under 300 B of heap on the host (with all four expressions: 338)");
    if (per_instance >= 300) broke("%ld B an instance", per_instance);
    else passed();
}

/* A line from (X0, 10.75) to (X1, 51.25), its points literal; and four in a repeat as `k`, x from X + STEP * k. */
#define LINE_AT(X0, X1) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[" X0 ",10.75],[" X1 ",51.25]]}"
#define LINE_Y_QUARTERS "{\"expr\":\"10.75 + 40.5 * i\"}"
#define QUARTER_LINES LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\"," \
    "\"points\":[[{\"expr\":\"10.25 + 20.5 * k\"}," LINE_Y_QUARTERS "],[{\"expr\":\"15.25 + 20.5 * k\"}," LINE_Y_QUARTERS "]]}]}")
#define QUARTERS_WRITTEN(X2) LINES_DOC(LINE_AT("10.25", "15.25") "," LINE_AT("30.75", "35.75") "," LINE_AT(X2, "56.25") "," \
    LINE_AT("71.75", "76.75"))
/* x from 10.1 + 12.3 k: a decimal the Q16 evaluator holds a few 2^-16 off the hundredths it is written in */
#define DECIMAL_LINES LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\"," \
    "\"points\":[[{\"expr\":\"10.1 + 12.3 * k\"}," LINE_Y_QUARTERS "],[{\"expr\":\"15.1 + 12.3 * k\"}," LINE_Y_QUARTERS "]]}]}")
#define DECIMALS_WRITTEN LINES_DOC(LINE_AT("10.1", "15.1") "," LINE_AT("22.4", "27.4") "," LINE_AT("34.7", "39.7") "," \
    LINE_AT("47", "52"))

/* `doc`'s strokes at each group side from 4096 px down, where a hundredth of a percent is 0.41 px; parsed as the panel
 * parses, its literal points packed. */
static void strokes_at_sides(const char *doc, char *out, size_t cap)
{
    lumilang_report_t report;
    world();
    luminode_pack_points = true;
    render(doc, "{}", &report);
    luminode_pack_points = false;
    lv_obj_t *group = by_id(lv_screen_active(), "meter");
    size_t at = 0;
    *out = '\0';
    for (int side = 4096; group && side > 4096 - 24 && at < cap; side--) {
        lv_obj_set_size(group, side, side);
        at += strlen(stroked_segments(out + at, cap - at) >= 0 ? out + at : "");
    }
}

/* @req UI-59: kept points are the hundredths a document writes, every one: a repeat's lines draw their written-out
 * literals at 24 sides where a hundredth moves a pixel, and the sweep tells a point one hundredth off. */
static void kept_points_are_the_written_hundredths(void)
{
    static char kept[16384], written[16384], off[16384];
    strokes_at_sides(QUARTER_LINES, kept, sizeof kept);
    strokes_at_sides(QUARTERS_WRITTEN("51.25"), written, sizeof written);
    start("4 lines on quarter percents draw their written-out literals at sides 4096..4073 px");
    if (!*kept || strcmp(kept, written)) broke("kept %.200s, written out %.200s", kept, written);
    else passed();
    strokes_at_sides(DECIMAL_LINES, kept, sizeof kept);
    strokes_at_sides(DECIMALS_WRITTEN, written, sizeof written);
    start("and so do 4 on decimals the Q16 evaluator holds off the grid by a few 2^-16 (10.1 + 12.3 k)");
    if (!*kept || strcmp(kept, written)) broke("kept %.200s, written out %.200s", kept, written);
    else passed();
    start("the sweep tells a point placed one hundredth off, either way (the control)");
    strokes_at_sides(QUARTERS_WRITTEN("51.26"), off, sizeof off);
    bool above = strcmp(off, written) != 0;
    strokes_at_sides(QUARTERS_WRITTEN("51.24"), off, sizeof off);
    if (!above || !strcmp(off, written)) broke("one hundredth %s draws the same", above ? "below" : "above");
    else passed();
    long per_instance = (built_bytes(LINES_DOC("{\"type\":\"repeat\",\"count\":12,\"as\":\"k\",\"children\":[{\"type\":\"line\","
                             "\"class\":\"l\",\"points\":[[{\"expr\":\"10.25 + 0.5 * k\"}," LINE_Y_QUARTERS "],[{\"expr\":\"15.25 + 0.5 * k\"},"
                             LINE_Y_QUARTERS "]]}]}")) - built_bytes(QUARTER_LINES)) / 8;
    start("and are kept as records, under 64 B an instance");
    if (per_instance >= 64) broke("%ld B an instance", per_instance);
    else passed();
    per_instance = (built_bytes(LINES_DOC("{\"type\":\"repeat\",\"count\":12,\"as\":\"k\",\"children\":[{\"type\":\"line\","
                        "\"class\":\"l\",\"points\":[[{\"expr\":\"10.1 + 1.3 * k\"}," LINE_Y_QUARTERS "],[{\"expr\":\"15.1 + 1.3 * k\"},"
                        LINE_Y_QUARTERS "]]}]}")) - built_bytes(DECIMAL_LINES)) / 8;
    start("decimal steps are kept as records too, under 64 B an instance");
    if (per_instance >= 64) broke("%ld B an instance", per_instance);
    else passed();
}

/* `doc`'s strokes drawn in ten 20-row bands of its 200 px root, each band's after a `|`; its literal points packed. */
static void strokes_in_bands(const char *doc, char *out, size_t cap)
{
    luminode_pack_points = true;
    lv_obj_t *group = meter_laid_out(doc, "{}");
    luminode_pack_points = false;
    size_t at = 0;
    *out = '\0';
    for (int band = 0; group && band < 10 && at < cap; band++) {
        lv_area_t clip = { 0, band * 20, 199, band * 20 + 19 };
        lvmock_fire_draw_clipped(group, &clip);
        at += (size_t) snprintf(out + at, cap - at, "|");
        for (int segment = 0; segment < lvmock_line_draws() && at < cap; segment++) {
            const lv_draw_line_dsc_t *line = lvmock_line_draw(segment);
            at += (size_t) snprintf(out + at, cap - at, "%g,%g;", (double) line->p1.y, (double) line->p2.y);
        }
    }
}

/* @req UI-59: a kept record a band misses is not drawn there, one whose stroke reaches into it is: 4 lines 3 px from a
 * band's edge draw in each band what their written-out lines draw. */
static void kept_points_draw_in_the_bands_they_reach(void)
{
    static char kept[2048], written[2048];
    strokes_in_bands(LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\","
                               "\"points\":[[10,{\"expr\":\"17 + 23 * k\"}],[90,{\"expr\":\"17 + 23 * k\"}]]}]}"), kept, sizeof kept);
    strokes_in_bands(LINES_DOC("{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,17],[90,17]]},"
                               "{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,40],[90,40]]},"
                               "{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,63],[90,63]]},"
                               "{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,86],[90,86]]}"), written, sizeof written);
    start("4 kept lines near band edges draw in each of ten bands what the written-out lines draw");
    if (!strchr(kept, ';') || strcmp(kept, written)) broke("kept %s, written out %s", kept, written);
    else passed();
}

/* Four lines whose points step by a third of a hundredth, off the hundredths grid: `Z` is "" or " + z" (a key, so each is a
 * shape_t with its float points); and the same twelve. */
#define OFF_GRID_LINE(COUNT, Z) LINES_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[{\"type\":\"line\"," \
    "\"class\":\"l\",\"points\":[[{\"expr\":\"10.0033 + 20.3333 * k" Z "\"},{\"expr\":\"10.7071 + 40.3333 * i" Z "\"}]," \
    "[{\"expr\":\"15.1234 + 20.3333 * k" Z "\"},{\"expr\":\"11.1111 + 40.3333 * i" Z "\"}]]}]}")

/* @req UI-59: a line whose computed points are off the hundredths grid is a record too, its points kept as floats (8 B a
 * point): it draws what the same line reading a key draws, fresh, resized and in each of ten bands, and holds under 80 B. */
static void off_grid_points_are_kept_as_floats(void)
{
    char kept[512], kept_resized[512], read[512], read_resized[512];
    int drawn = strokes_then_resized(OFF_GRID_LINE("4", ""), "{}", kept, kept_resized, sizeof kept);
    strokes_then_resized(OFF_GRID_LINE("4", " + z"), "{\"z\":0}", read, read_resized, sizeof read);
    start("4 lines off the hundredths grid draw what the same lines reading a key draw, and again resized");
    if (drawn != 4 || strcmp(kept, read) || strcmp(kept_resized, read_resized))
        broke("%d drawn: %s | %s, reading a key %s | %s", drawn, kept, kept_resized, read, read_resized);
    else passed();
    static char banded[2048], banded_read[2048];
    strokes_in_bands(LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\","
                               "\"points\":[[10.0033,{\"expr\":\"17.0071 + 23.0011 * k\"}],[90.0021,{\"expr\":\"17.0071 + 23.0011 * k\"}]]}]}"),
                     banded, sizeof banded);
    strokes_in_bands(LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\","
                               "\"points\":[[10.0033,{\"expr\":\"17.0071 + 23.0011 * k + z\"}],[90.0021,{\"expr\":\"17.0071 + 23.0011 * k + z\"}]]}]}"),
                     banded_read, sizeof banded_read);
    start("4 such lines near band edges draw in each of ten bands what the same lines reading a key draw");
    if (!strchr(banded, ';') || strcmp(banded, banded_read)) broke("kept %s, reading a key %s", banded, banded_read);
    else passed();
    long per_instance = (built_bytes(OFF_GRID_LINE("12", "")) - built_bytes(OFF_GRID_LINE("4", ""))) / 8;
    start("and each holds under 80 B of heap on the host (a shape_t and its line_draw_t: 290)");
    if (per_instance >= 80) broke("%ld B an instance", per_instance);
    else passed();
}

/* @req UI-59: a repeat of one box reading only its index is one template: it draws what its instances written out
 * draw, fresh and resized, placed in even steps or not and some hidden; an instance placed in even steps holds no
 * heap, one placed otherwise only its place (4 B). */
static void a_repeat_of_one_box_is_a_template(void)
{
    static const struct { const char *name, *run, *written; } cases[] = {
        { "4 boxes placed in even steps", DOTS("4", EVEN("i"), ""),
          DOTS_DOC(DOT(EVEN("0"), "") "," DOT(EVEN("1"), "") "," DOT(EVEN("2"), "") "," DOT(EVEN("3"), "")) },
        { "4 boxes placed by a cosine, odd ones hidden", DOTS("4", UNEVEN("i"), HIDE_ODD),
          DOTS_DOC(DOT(UNEVEN("0"), HIDE_AT("0")) "," DOT(UNEVEN("1"), HIDE_AT("1")) "," DOT(UNEVEN("2"), HIDE_AT("2")) ","
                   DOT(UNEVEN("3"), HIDE_AT("3"))) },
        { "3 boxes placed in even steps", DOTS("3", EVEN("i"), ""),
          DOTS_DOC(DOT(EVEN("0"), "") "," DOT(EVEN("1"), "") "," DOT(EVEN("2"), "")) },
        { "2 boxes placed by a cosine, the odd one hidden", DOTS("2", UNEVEN("i"), HIDE_ODD),
          DOTS_DOC(DOT(UNEVEN("0"), HIDE_AT("0")) "," DOT(UNEVEN("1"), HIDE_AT("1"))) },
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        char run[512], run_resized[512], written[512], written_resized[512], name[160];
        boxes_then_resized(cases[index].run, run, run_resized, sizeof run);
        boxes_then_resized(cases[index].written, written, written_resized, sizeof written);
        snprintf(name, sizeof name, "a repeat of %s draws them written out, fresh and resized", cases[index].name);
        start(name);
        if (!*run || strcmp(run, written) || strcmp(run_resized, written_resized))
            broke("%s | %s, written out %s | %s", run, run_resized, written, written_resized);
        else passed();
    }
    long even = (built_bytes(DOTS("16", EVEN("i"), "")) - built_bytes(DOTS("4", EVEN("i"), ""))) / 12;
    start("a box placed in even steps holds no heap an instance");
    if (even > 0) broke("%ld B an instance", even);
    else passed();
    long uneven = (built_bytes(DOTS("16", UNEVEN("i"), "")) - built_bytes(DOTS("4", UNEVEN("i"), ""))) / 12;
    start("one placed by a cosine holds its place, 4 B an instance");
    if (uneven > 4) broke("%ld B an instance", uneven);
    else passed();
}

/* `n` copies of `one`, comma-joined, into `out`. */
static char *copies(char *out, size_t cap, const char *one, int n)
{
    size_t at = 0;
    for (int k = 0; k < n && at < cap; k++) at += (size_t) snprintf(out + at, cap - at, "%s%s", k ? "," : "", one);
    return out;
}

/* How many boxes a group draws whose children are `kids`, and the report's ignored count. */
static int boxes_drawn(const char *kids, int *ignored)
{
    static char doc[16384];
    lumilang_report_t rep;
    snprintf(doc, sizeof doc, GRID_DOC("%s"), kids);
    world();
    render(doc, "{\"lvl\":9}", &rep);
    lv_obj_t *m = by_id(lv_screen_active(), "meter");
    *ignored = rep.ignored_props;
    if (!m) return -1;
    lv_obj_update_layout(m);
    lvmock_fire_draw(m);
    return lvmock_rect_draws();
}

#define BOX "{\"type\":\"box\",\"width\":2,\"height\":2,\"class\":\"c\"}"

/* @req UI-59: a template counts against the 1024-shape cap as its instances written out, as lumilangcheck counts it. */
static void templates_count_their_instances(void)
{
    static char kids[4096];
    int ignored, drawn;
    copies(kids, sizeof kids, "{\"type\":\"repeat\",\"count\":16,\"as\":\"row\",\"children\":[{\"type\":\"repeat\",\"count\":16,"
           "\"children\":[" BOX "]}]}", 4);
    start("four templates of 16 x 16 boxes: 1024 drawn");
    drawn = boxes_drawn(kids, &ignored);
    if (drawn != 1024 || ignored) broke("%d drawn, %d ignored", drawn, ignored);
    else passed();
    strcat(kids, "," BOX);
    start("one box more beside the templates, 1025: none drawn");
    drawn = boxes_drawn(kids, &ignored);
    if (drawn != 0 || !ignored) broke("%d drawn, %d ignored", drawn, ignored);
    else passed();
}

/* @req UI-59: the caps count nested instances as lumilangcheck does (test_nested_repeat.mjs): 1024 shapes and 255 repeat
 * entries draw, one more of either draws nothing; a third level is not drawn (F112). */
static void nested_caps_count_as_lumilangcheck(void)
{
    static char four[256], kids[4096];
    int ign;
    copies(four, sizeof four, BOX, 4);
    snprintf(kids, sizeof kids, "{\"type\":\"repeat\",\"count\":16,\"as\":\"row\",\"children\":[{\"type\":\"repeat\",\"count\":16,"
             "\"children\":[%s]}]}", four);
    start("16 rows of 16 instances of 4 boxes: 1024 drawn");
    int n = boxes_drawn(kids, &ign);
    if (n != 1024 || ign) broke("%d drawn, %d ignored", n, ign);
    else passed();
    strcat(kids, "," BOX);
    start("one box more, 1025: none drawn");
    n = boxes_drawn(kids, &ign);
    if (n != 0 || !ign) broke("%d drawn, %d ignored", n, ign);
    else passed();
    for (int parts = 15; parts <= 16; parts++) {
        int at = snprintf(kids, sizeof kids, "{\"type\":\"repeat\",\"count\":16,\"as\":\"row\",\"children\":[");
        at += (int) strlen(copies(kids + at, sizeof kids - (size_t) at, "{\"type\":\"repeat\",\"count\":1,\"children\":[" BOX "]}", parts));
        snprintf(kids + at, sizeof kids - (size_t) at, "]}");
        start(parts == 15 ? "16 rows of 15 inner repeats, 240 entries: 240 drawn" : "16 rows of 16, 256 entries: none drawn (F113)");
        n = boxes_drawn(kids, &ign);
        if (parts == 15 ? n != 240 || ign : n != 0 || !ign) broke("%d drawn, %d ignored", n, ign);
        else passed();
    }
    start("a repeat three deep is not drawn, its siblings are (F112)");
    n = boxes_drawn("{\"type\":\"repeat\",\"count\":2,\"as\":\"row\",\"children\":[{\"type\":\"repeat\",\"count\":2,\"children\":["
                    BOX ",{\"type\":\"repeat\",\"count\":2,\"children\":[" BOX "]}]}]}", &ign);
    if (n != 4 || !ign) broke("%d drawn, %d ignored", n, ign);
    else passed();
}

/* The areas the last patch invalidated, as "x1,y1,x2,y2;" each. */
static void invalid_areas(char *out, size_t cap)
{
    *out = '\0';
    for (int index = 0, at = 0; index < lvmock_inv_areas() && (size_t) at < cap; index++) {
        const lv_area_t *area = lvmock_inv_area(index);
        at += snprintf(out + at, cap - (size_t) at, "%d,%d,%d,%d;", (int) area->x1, (int) area->y1, (int) area->x2, (int) area->y2);
    }
}

/* `doc` under `state`, then patched to each of `thens` in turn: after each patch, what the group strokes and fills and the
 * areas the patch invalidated, "|" between them. */
static void patch_trail(const char *doc, const char *state, const char *const *thens, int patches, char *out, size_t cap)
{
    lumilang_report_t report;
    lv_obj_t *group = meter_laid_out(doc, state);
    *out = '\0';
    for (int patch = 0; group && patch < patches; patch++) {
        char invalid[256], drawn[512];
        lvmock_inv_reset();
        render(doc, thens[patch], &report);
        invalid_areas(invalid, sizeof invalid);
        stroked_segments(drawn, sizeof drawn);
        size_t at = strlen(out);
        snprintf(out + at, cap - at, "%s %s/%d rect|", drawn, invalid, lvmock_rect_draws());
        char rects[512];
        lvmock_fire_draw(group);
        for (int draw = 0, used = 0; draw < lvmock_rect_draws() && (size_t) used < sizeof rects; draw++) {
            const lv_area_t *area = lvmock_rect_draw(draw);
            used += snprintf(rects + used, sizeof rects - (size_t) used, "%d,%d,%d,%d;", (int) area->x1, (int) area->y1, (int) area->x2, (int) area->y2);
        }
        at = strlen(out);
        snprintf(out + at, cap - at, "%s|", rects);
    }
}

/* Bar K of a repeat as `k` or written out: its top reads `top`, its class `hot`, its turn `turn`, its hiding `n`. */
#define READ_BAR(K) "{\"type\":\"polygon\",\"class\":[\"p\",{\"expr\":\"hot == " K "\",\"then\":\"q\"}],\"hidden\":{\"expr\":\"" K \
    " >= n\"},\"rotate\":{\"expr\":\"turn + " K "\"},\"points\":[[{\"expr\":\"10 + 20 * " K "\"},80],[{\"expr\":\"16 + 20 * " K \
    "\"},80],[{\"expr\":\"16 + 20 * " K "\"},{\"expr\":\"top - " K " * 7\"}],[{\"expr\":\"10 + 20 * " K "\"},{\"expr\":\"top - " K " * 7\"}]]}"
#define READS_DOC_STROKE(KIDS, WIDTH) \
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\",\"stroke-color\":\"ok\"},\"q\":{\"fill-color\":\"danger\"," \
    "\"stroke-color\":\"warn\",\"stroke-width\":" WIDTH "}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[" KIDS "]}]}}"
#define READS_DOC(KIDS) READS_DOC_STROKE(KIDS, "3")
#define READ_BARS(COUNT) READS_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[" READ_BAR("k") "]}")
#define READ_BARS_STROKE(COUNT, WIDTH) \
    READS_DOC_STROKE("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[" READ_BAR("k") "]}", WIDTH)
#define EASED_BARS(COUNT) \
    READS_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"binding\":{\"r\":{\"$\":\"top\",\"ease\":\"follow\"}}," \
              "\"children\":[{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[{\"expr\":\"10 + 20 * k\"},80],[{\"expr\":\"16 + 20 * k\"},80]," \
              "[{\"expr\":\"16 + 20 * k\"},{\"expr\":\"r - k * 7\"}]]}]}")
#define READ_BARS_WRITTEN READS_DOC(READ_BAR("0") "," READ_BAR("1") "," READ_BAR("2") "," READ_BAR("3"))
/* Spoke K reads the box (`vw`, `vh`) in its points and its index in its turn, as instrument_radar's rings. */
#define BOX_SPOKE(K) "{\"type\":\"line\",\"class\":\"p\",\"rotate\":{\"expr\":\"" K " * 30\"},\"points\":[{\"x\":{\"expr\":\"50 + 40 * min(vh, vw)\"}," \
    "\"y\":50},{\"x\":{\"expr\":\"50 - 40 * min(vh, vw)\"},\"y\":50}]}"

/* Point expressions and class resolutions of the last patch in `doc`'s trail of `thens`. */
static void trail_costs(const char *doc, const char *const *thens, int patches, uint32_t *evaluated, uint32_t *resolved)
{
    lumilang_report_t report;
    uint32_t reads, before, after, classes;
    if (!meter_laid_out(doc, "{\"top\":40,\"n\":4,\"hot\":1,\"turn\":0}")) return;
    for (int patch = 0; patch < patches - 1; patch++) render(doc, thens[patch], &report);
    lumilang_eval_debug_counts(&reads, &before);
    classes = lumilang_class_debug_count();
    render(doc, thens[patches - 1], &report);
    lumilang_eval_debug_counts(&reads, &after);
    *evaluated = after - before;
    *resolved = lumilang_class_debug_count() - classes;
}

/* @req UI-59 @req UI-43: a repeat's polygon whose points, turn, class and hiding read keys is a record (#3678): through
 * moves, a flipped class, hiding, showing and a turn it draws and invalidates as its polygons written out, evaluating and
 * resolving no more than they do; one reading the box draws its lines written out, resized too; each holds a record. */
static void a_repeat_whose_points_read_is_a_record(void)
{
    static const char *const thens[] = {
        "{\"top\":30,\"n\":4,\"hot\":1,\"turn\":0}", "{\"top\":30,\"n\":4,\"hot\":2,\"turn\":0}",
        "{\"top\":30,\"n\":2,\"hot\":2,\"turn\":0}", "{\"top\":20,\"n\":4,\"hot\":2,\"turn\":0}",
        "{\"top\":20,\"n\":4,\"hot\":2,\"turn\":15}", "{\"top\":25,\"n\":4,\"hot\":2,\"turn\":15}",
    };
    enum { PATCHES = sizeof thens / sizeof thens[0] };
    static char repeated[8192], written[8192];
    patch_trail(READ_BARS("4"), "{\"top\":40,\"n\":4,\"hot\":1,\"turn\":0}", thens, PATCHES, repeated, sizeof repeated);
    patch_trail(READ_BARS_WRITTEN, "{\"top\":40,\"n\":4,\"hot\":1,\"turn\":0}", thens, PATCHES, written, sizeof written);
    start("4 bars reading keys in points, turn, class and hiding draw and invalidate as written out over 6 patches");
    if (!*repeated || strcmp(repeated, written)) broke("%s\n    written out %s", repeated, written);
    else passed();
    uint32_t evaluated = 0, resolved = 0, written_evaluated = 0, written_resolved = 0;
    trail_costs(READ_BARS("4"), thens, PATCHES, &evaluated, &resolved);
    trail_costs(READ_BARS_WRITTEN, thens, PATCHES, &written_evaluated, &written_resolved);
    start("and a patch moving only their tops runs their point expressions and resolves no class, as written out");
    if (evaluated != written_evaluated || resolved != written_resolved || !evaluated || resolved)
        broke("%u run, %u resolved, written out %u, %u", (unsigned) evaluated, (unsigned) resolved, (unsigned) written_evaluated,
              (unsigned) written_resolved);
    else passed();
    char spokes[512], spokes_resized[512], spokes_written[512], spokes_written_resized[512];
    int drawn = strokes_then_resized(READS_DOC("{\"type\":\"repeat\",\"count\":3,\"children\":[" BOX_SPOKE("i") "]}"), "{}", spokes,
                                     spokes_resized, sizeof spokes);
    strokes_then_resized(READS_DOC(BOX_SPOKE("0") "," BOX_SPOKE("1") "," BOX_SPOKE("2")), "{}", spokes_written, spokes_written_resized,
                         sizeof spokes_written);
    start("3 spokes whose points read the box draw the spokes written out, and again resized");
    if (drawn != 3 || strcmp(spokes, spokes_written) || strcmp(spokes_resized, spokes_written_resized))
        broke("%d drawn: %s | %s, written out %s | %s", drawn, spokes, spokes_resized, spokes_written, spokes_written_resized);
    else passed();
    long per_instance = (built_bytes(READ_BARS("12")) - built_bytes(READ_BARS("4"))) / 8;
    start("and such a bar holds under 128 B of heap an instance on the host (as a shape_t and its line: 323)");
    if (per_instance >= 128) broke("%ld B an instance", per_instance);
    else passed();
    long eased = (built_bytes(EASED_BARS("12")) - built_bytes(EASED_BARS("4"))) / 8;
    long wide = (built_bytes(READ_BARS_STROKE("12", "300")) - built_bytes(READ_BARS_STROKE("4", "300"))) / 8;
    start("but one reading an eased binding, or whose class strokes past 255 px, stays a whole shape (over 200 B)");
    if (eased < 200 || wide < 200) broke("%ld B eased, %ld B wide", eased, wide);
    else passed();
}

#define BAR_DOC(KIDS) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"},\"d\":{\"background-color\":\"warn\"},\"l\":{\"stroke-color\":\"ok\"}},\"root\":{\"type\":\"box\"," \
    "\"width\":200,\"height\":200,\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":60,\"height\":60," \
    "\"binding\":{\"lvl\":{\"$\":\"lvl\"}},\"children\":[" KIDS "]}]}}"
#define BAR(X, HIDDEN) "{\"type\":\"box\",\"width\":8,\"height\":8,\"class\":\"c\",\"at\":{\"x\":" X ",\"y\":30}," \
    "\"hidden\":{\"expr\":\"" HIDDEN "\"}}"
#define STEPPED(N) "{\"expr\":\"10 + step * " N "\"}"
#define SPOKE(ROTATE) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[50,10],[50,40]],\"rotate\":{\"expr\":\"" ROTATE "\"}}"
#define SPOKE_HIDING(ROTATE, HIDDEN) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[50,10],[50,40]],\"rotate\":{\"expr\":\"" ROTATE \
    "\"},\"hidden\":{\"expr\":\"" HIDDEN "\"}}"
#define TURNED_BAR(ROTATE) "{\"type\":\"box\",\"width\":8,\"height\":8,\"class\":\"c\",\"at\":{\"x\":30,\"y\":30},\"rotate\":{\"expr\":\"" ROTATE "\"}}"
#define PETAL(ROTATE, HIDDEN) "{\"type\":\"polygon\",\"class\":\"c\",\"points\":[[30,20],[38,20],[38,34],[30,34],[28,27]],\"rotate\":{\"expr\":\"" ROTATE \
    "\"},\"hidden\":{\"expr\":\"" HIDDEN "\"}}"
#define LIT(COND, X) "{\"type\":\"box\",\"width\":8,\"height\":8,\"class\":[\"c\",{\"expr\":\"" COND "\",\"then\":\"d\"}],\"at\":{\"x\":" X ",\"y\":30}}"
#define WIDE(W) "{\"type\":\"box\",\"class\":\"c\",\"height\":8,\"at\":{\"x\":30,\"y\":30},\"width\":{\"expr\":\"" W "\"}}"

#define TAG(Y) "{\"type\":\"label\",\"class\":\"c\",\"text\":{\"expr\":\"i < lvl\",\"then\":\"on\",\"else\":\"off\"},\"at\":{\"x\":30,\"y\":{\"expr\":\"" Y "\"}}}"

/* @req UI-59: a repeat whose `at`, `hidden` or `rotate` reads state or a bound value is one template, re-read when the
 * value moves: it draws what its instances written out draw and invalidates the areas they invalidate. */
static void a_repeat_that_reads_is_a_template(void)
{
    static const struct { const char *name, *run, *written, *state, *then[4]; } cases[] = {
        { "hidden by a bound value",
          BAR_DOC("{\"type\":\"repeat\",\"count\":6,\"children\":[" BAR("{\"expr\":\"10 + 15 * i\"}", "lvl <= i") "]}"),
          BAR_DOC(BAR("10", "lvl <= 0") "," BAR("25", "lvl <= 1") "," BAR("40", "lvl <= 2") "," BAR("55", "lvl <= 3") ","
                  BAR("70", "lvl <= 4") "," BAR("85", "lvl <= 5")),
          "{\"lvl\":4}", { "{\"lvl\":1}", "{\"lvl\":6}", "{\"lvl\":6}", "{\"lvl\":0}" } },
        { "placed by a key",
          BAR_DOC("{\"type\":\"repeat\",\"count\":5,\"children\":[" BAR("{\"expr\":\"10 + step * i * i\"}", "0") "]}"),
          BAR_DOC(BAR(STEPPED("0"), "0") "," BAR(STEPPED("1"), "0") "," BAR(STEPPED("4"), "0") ","
                  BAR(STEPPED("9"), "0") "," BAR(STEPPED("16"), "0")),
          "{\"step\":3}", { "{\"step\":1}", "{\"step\":4}", "{\"step\":4,\"lvl\":1}", "{\"step\":0}" } },
        { "turned by a key",
          BAR_DOC("{\"type\":\"repeat\",\"count\":5,\"children\":[" SPOKE("turn + 30 * i") "]}"),
          BAR_DOC(SPOKE("turn + 0") "," SPOKE("turn + 30") "," SPOKE("turn + 60") "," SPOKE("turn + 90") "," SPOKE("turn + 120")),
          "{\"turn\":10}", { "{\"turn\":40}", "{\"turn\":40}", "{\"turn\":0}" } },
        { "turned by a line of its index",
          BAR_DOC("{\"type\":\"repeat\",\"count\":5,\"children\":[" SPOKE("i * 33.75 - 135") "]}"),
          BAR_DOC(SPOKE("0 * 33.75 - 135") "," SPOKE("1 * 33.75 - 135") "," SPOKE("2 * 33.75 - 135") "," SPOKE("3 * 33.75 - 135") ","
                  SPOKE("4 * 33.75 - 135")),
          "{\"lvl\":2}", { "{\"lvl\":5}", "{\"lvl\":5}" } },
        { "turned by a line of both its indexes",
          BAR_DOC("{\"type\":\"repeat\",\"count\":3,\"as\":\"k\",\"children\":[{\"type\":\"repeat\",\"count\":4,\"children\":["
                  SPOKE("(k * 4 + i) * 6.75 - 135") "]}]}"),
          BAR_DOC(SPOKE("0 * 6.75 - 135") "," SPOKE("1 * 6.75 - 135") "," SPOKE("2 * 6.75 - 135") "," SPOKE("3 * 6.75 - 135") ","
                  SPOKE("4 * 6.75 - 135") "," SPOKE("5 * 6.75 - 135") "," SPOKE("6 * 6.75 - 135") "," SPOKE("7 * 6.75 - 135") ","
                  SPOKE("8 * 6.75 - 135") "," SPOKE("9 * 6.75 - 135") "," SPOKE("10 * 6.75 - 135") "," SPOKE("11 * 6.75 - 135")),
          "{\"lvl\":2}", { "{\"lvl\":5}" } },
        { "turned by a line of one index and bent by the other",
          BAR_DOC("{\"type\":\"repeat\",\"count\":3,\"as\":\"k\",\"children\":[{\"type\":\"repeat\",\"count\":4,\"children\":["
                  SPOKE("(k * 5 + i) * 6.75") "]}]}"),
          BAR_DOC(SPOKE("0 * 6.75") "," SPOKE("1 * 6.75") "," SPOKE("2 * 6.75") "," SPOKE("3 * 6.75") "," SPOKE("5 * 6.75") ","
                  SPOKE("6 * 6.75") "," SPOKE("7 * 6.75") "," SPOKE("8 * 6.75") "," SPOKE("10 * 6.75") "," SPOKE("11 * 6.75") ","
                  SPOKE("12 * 6.75") "," SPOKE("13 * 6.75")),
          "{\"lvl\":2}", { "{\"lvl\":5}" } },
        { "turned by a step a float cannot add",
          BAR_DOC("{\"type\":\"repeat\",\"count\":9,\"children\":[" SPOKE("i * 0.1 + 0.07") "]}"),
          BAR_DOC(SPOKE("0 * 0.1 + 0.07") "," SPOKE("1 * 0.1 + 0.07") "," SPOKE("2 * 0.1 + 0.07") "," SPOKE("3 * 0.1 + 0.07") ","
                  SPOKE("4 * 0.1 + 0.07") "," SPOKE("5 * 0.1 + 0.07") "," SPOKE("6 * 0.1 + 0.07") "," SPOKE("7 * 0.1 + 0.07") ","
                  SPOKE("8 * 0.1 + 0.07")),
          "{\"lvl\":2}", { "{\"lvl\":5}" } },
        { "turned by a line and hidden by its index",
          BAR_DOC("{\"type\":\"repeat\",\"count\":7,\"children\":[" SPOKE_HIDING("i * 20", "i % 3 == 1") "]}"),
          BAR_DOC(SPOKE_HIDING("0 * 20", "0 % 3 == 1") "," SPOKE_HIDING("1 * 20", "1 % 3 == 1") "," SPOKE_HIDING("2 * 20", "2 % 3 == 1") ","
                  SPOKE_HIDING("3 * 20", "3 % 3 == 1") "," SPOKE_HIDING("4 * 20", "4 % 3 == 1") "," SPOKE_HIDING("5 * 20", "5 % 3 == 1") ","
                  SPOKE_HIDING("6 * 20", "6 % 3 == 1")),
          "{\"lvl\":2}", { "{\"lvl\":5}", "{\"lvl\":0}" } },
        { "hidden by its index and a key",
          BAR_DOC("{\"type\":\"repeat\",\"count\":6,\"children\":[" SPOKE_HIDING("i * 20", "i < lvl") "]}"),
          BAR_DOC(SPOKE_HIDING("0 * 20", "0 < lvl") "," SPOKE_HIDING("1 * 20", "1 < lvl") "," SPOKE_HIDING("2 * 20", "2 < lvl") ","
                  SPOKE_HIDING("3 * 20", "3 < lvl") "," SPOKE_HIDING("4 * 20", "4 < lvl") "," SPOKE_HIDING("5 * 20", "5 < lvl")),
          "{\"lvl\":2}", { "{\"lvl\":4}", "{\"lvl\":0}" } },
        { "box that turns by a line, which a box does not use",
          BAR_DOC("{\"type\":\"repeat\",\"count\":5,\"children\":[" TURNED_BAR("i * 33.75") "]}"),
          BAR_DOC(TURNED_BAR("0 * 33.75") "," TURNED_BAR("1 * 33.75") "," TURNED_BAR("2 * 33.75") "," TURNED_BAR("3 * 33.75") "," TURNED_BAR("4 * 33.75")),
          "{\"lvl\":2}", { "{\"lvl\":5}" } },
        { "a closed polygon turned and hidden by its index",
          BAR_DOC("{\"type\":\"repeat\",\"count\":5,\"children\":[" PETAL("i * 40", "i < lvl") "]}"),
          BAR_DOC(PETAL("0 * 40", "0 < lvl") "," PETAL("1 * 40", "1 < lvl") "," PETAL("2 * 40", "2 < lvl") "," PETAL("3 * 40", "3 < lvl") ","
                  PETAL("4 * 40", "4 < lvl")),
          "{\"lvl\":2}", { "{\"lvl\":4}", "{\"lvl\":0}", "{\"lvl\":6}" } },
        { "lit by a condition on its index and a bound value",
          BAR_DOC("{\"type\":\"repeat\",\"count\":6,\"children\":[" LIT("i < lvl", "{\"expr\":\"10 + 15 * i\"}") "]}"),
          BAR_DOC(LIT("0 < lvl", "10") "," LIT("1 < lvl", "25") "," LIT("2 < lvl", "40") "," LIT("3 < lvl", "55") "," LIT("4 < lvl", "70") ","
                  LIT("5 < lvl", "85")),
          "{\"lvl\":2}", { "{\"lvl\":5}", "{\"lvl\":0}", "{\"lvl\":6}", "{\"lvl\":3}" } },
        { "sized by its index",
          BAR_DOC("{\"type\":\"repeat\",\"count\":5,\"children\":[" WIDE("4 + i * 3") "]}"),
          BAR_DOC(WIDE("4 + 0 * 3") "," WIDE("4 + 1 * 3") "," WIDE("4 + 2 * 3") "," WIDE("4 + 3 * 3") "," WIDE("4 + 4 * 3")),
          "{\"lvl\":2}", { "{\"lvl\":5}" } },
    };
    luminode_pack_points = true;   /* as the panel parses: a line's points are packed, which a template record needs */
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        static char run[4096], written[4096];
        int patches = 0;
        while (patches < 4 && cases[index].then[patches]) patches++;
        patch_trail(cases[index].run, cases[index].state, cases[index].then, patches, run, sizeof run);
        patch_trail(cases[index].written, cases[index].state, cases[index].then, patches, written, sizeof written);
        char name[160];
        snprintf(name, sizeof name, "a repeat %s, patched %d times, draws and invalidates as its instances written out", cases[index].name, patches);
        start(name);
        if (!*run || strcmp(run, written)) broke("%s\n    written out %s", run, written);
        else passed();
    }
    luminode_pack_points = false;
}

/* @req UI-59: what a repeat's instance holds, by the heap its document takes for twelve more of them. */
static void a_repeat_instance_holds_little(void)
{
    luminode_pack_points = false;
    long hidden = (built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":16,\"children\":[" BAR("{\"expr\":\"10 + 5 * i\"}", "lvl <= i") "]}"))
                 - built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":4,\"children\":[" BAR("{\"expr\":\"10 + 5 * i\"}", "lvl <= i") "]}"))) / 12;
    start("one hidden by a bound value holds a bit, 1 B at most, an instance");
    if (hidden > 1) broke("%ld B an instance", hidden);
    else passed();
    luminode_pack_points = false;
    long sized = (built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":16,\"children\":[" WIDE("4 + i * 3") "]}"))
                 - built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":4,\"children\":[" WIDE("4 + i * 3") "]}"))) / 12;
    start("one sized by its index holds its size and its place, 8 B at most, an instance");
    if (sized > 8) broke("%ld B an instance", sized);
    else passed();
    long tagged = (built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":16,\"children\":[" TAG("10 + i * 9") "]}"))
                  - built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":4,\"children\":[" TAG("10 + i * 9") "]}"))) / 12;
    start("one label holds its place and its text's start, 8 B at most, an instance");
    if (tagged > 8) broke("%ld B an instance", tagged);
    else passed();
}

int main(void)
{
    lvmock_pool(LVMOCK_POOL_TOTAL, 256);
    printf("UI-59 - a `shapes` group, one widget, repainted per child\n\n");
    a_group_is_one_widget();
    a_relit_run_invalidates_only_its_cells();
    a_scatter_stays_within_the_area_budget();
    an_unrelated_key_invalidates_nothing();
    a_widget_condition_reads_its_instance();
    a_swapped_class_resizes_its_shape();
    a_record_that_reads_invalidates_old_and_new();
    a_box_record_follows_a_theme_change();
    repeat_records_read_their_instance();
    records_repaint_only_what_changed();
    stated_defaults_draw_as_none();
    a_replaced_document_gives_back_its_expressions();
    each_instance_reads_its_own_param();
    one_compile_per_text();
    point_names_resolve_once_a_pass();
    an_unread_key_reads_no_shape();
    a_moved_global_reads_its_shape();
    a_hidden_shape_reads_nothing_until_shown();
    a_frame_reads_only_what_tick_feeds();
    a_frame_reads_a_ticking_side_and_a_shown_box();
    a_class_resolves_only_when_a_branch_moves();
    repeat_instances_share_a_resolution();
    a_class_costs_the_same_anywhere_in_the_table();
    a_class_named_like_a_word_applies();
    a_pool_lookup_does_not_grow_with_the_pool();
    a_patched_number_is_parsed_once();
    a_shared_turn_is_computed_once();
    turned_records_project_once();
    a_nested_repeat_draws_its_grid();
    points_read_a_flat_repeats_as();
    points_of_the_index_alone_are_records();
    kept_points_are_the_written_hundredths();
    kept_points_draw_in_the_bands_they_reach();
    off_grid_points_are_kept_as_floats();
    nested_caps_count_as_lumilangcheck();
    templates_count_their_instances();
    a_line_keeps_only_the_points_that_read();
    a_repeat_whose_points_read_is_a_record();
    a_repeat_of_one_box_is_a_template();
    a_repeat_that_reads_is_a_template();
    a_repeat_instance_holds_little();
    printf("\nUI-59: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
