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
#include "lumilang_test_util.h"

/* 14 cells, 10 px apart in a 20x140 group: cell i is centred at y = 140 - 10i - 5. */
#define CELL_DOC(LIT) \
    "{\"lumilang\":1,\"classes\":{\"lit\":{\"background_color\":\"ok\"}," \
    "\"dim\":{\"background_color\":\"ok\",\"background_opacity\":25}}," \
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
        "{\"lumilang\":1,\"classes\":{\"cell\":{\"width\":14},\"lit\":{\"background_color\":\"ok\"},\"wide\":{\"width\":18}},"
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
        "{\"lumilang\":1,\"classes\":{\"lit\":{\"background_color\":\"ok\"},\"dim\":{\"background_opacity\":25}},"
        "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"repeat\",\"count\":4,\"children\":["
        "{\"type\":\"box\",\"id\":\"c\",\"class\":{\"expr\":\"lvl > i\",\"then\":\"lit\",\"else\":\"dim\"}}]}]}}";
    world();
    render(doc, "{\"lvl\":4}", &rep);
    render_t r = render(doc, "{\"lvl\":1}", &rep);
    start("a widget's expr class in a bindingless repeat is re-read per instance: cells 1..3 go dim");
    if (!rebuilt(&r)) broke("the patch kept every cell lit");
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
    printf("\nUI-59: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
