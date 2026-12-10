/* UI-59 on the records build, read from what the display is told and what a frame draws: a `shapes` group draws its
 * children itself as one record, and a state change marks only the children it changed (SPEC "Shapes").
 *
 *     python3 panel/test/test_lumilang_shapes.py
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Heap bytes asked for and not yet freed: test_lumilang_shapes.py links lvglcmp's counting allocator with --wrap. */
#include "lvglcmp/cmp_heap.h"
#include "lvglcmp/cmp_heap.c"

#include "lumilang_colors.h"
#include "lumilang_ids.h"
#include "lumilang_records_rig.h"
#include "lumilang_theme.h"
#include "misc/lv_area_private.h"
#include "display/lv_display_private.h"   /* the glass's list is the display's: inv_areas, inv_p */
#include "core/lv_refr_private.h"

void lumilang_dirty_debug(const lv_area_t *area);   /* LUMILANG_TEST_HOOKS: an area marked as the ground and the layers mark one */

/* Each lv_draw_rect() since the last frame began (test_lumilang_shapes.py links --wrap=lv_draw_rect). */
#define RECTS_KEPT 1100   /* the cap claims draw 1024 */
static lv_area_t s_rect[RECTS_KEPT];
static uint32_t s_fill[RECTS_KEPT];
static lv_opa_t s_opacity[RECTS_KEPT];
static int32_t s_border[RECTS_KEPT];
static int s_rects;

void __real_lv_draw_rect(lv_layer_t *layer, const lv_draw_rect_dsc_t *dsc, const lv_area_t *coords);
void __wrap_lv_draw_rect(lv_layer_t *layer, const lv_draw_rect_dsc_t *dsc, const lv_area_t *coords)
{
    if (s_rects < RECTS_KEPT) {
        s_rect[s_rects] = *coords;
        s_fill[s_rects] = dsc->bg_opa > LV_OPA_MIN ? lv_color_to_u32(dsc->bg_color) & 0xffffffu : 0;
        s_opacity[s_rects] = dsc->bg_opa;
        s_border[s_rects] = dsc->border_opa > LV_OPA_MIN ? dsc->border_width : 0;
    }
    s_rects++;
    __real_lv_draw_rect(layer, dsc, coords);
}

/* A plain box LumiLang fills itself, without lv_draw_rect(): kept as the wrap keeps one (LUMILANG_TEST_HOOKS). */
void lumilang_box_drawn_debug(const lv_area_t *box, lv_color_t colour, lv_opa_t opacity)
{
    if (s_rects < RECTS_KEPT) {
        s_rect[s_rects] = *box;
        s_fill[s_rects] = opacity > LV_OPA_MIN ? lv_color_to_u32(colour) & 0xffffffu : 0;
        s_opacity[s_rects] = opacity;
        s_border[s_rects] = 0;
    }
    s_rects++;
}

/* Whether `a` and `b` share a pixel; whether `inner` lies within `outer`. */
static bool overlaps(const lv_area_t *a, const lv_area_t *b) { return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2; }

static bool within(const lv_area_t *inner, const lv_area_t *outer)
{
    return inner->x1 >= outer->x1 && inner->y1 >= outer->y1 && inner->x2 <= outer->x2 && inner->y2 <= outer->y2;
}

/* The group the claims read, as the dump places it; areas below are relative to its top left, as a group draws them. */
static lv_area_t s_group;

static bool group_at(const char *id)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return false;
    s_group = row.area;
    return true;
}

static lv_area_t relative(const lv_area_t *a)
{
    return (lv_area_t) { a->x1 - s_group.x1, a->y1 - s_group.y1, a->x2 - s_group.x1, a->y2 - s_group.y1 };
}

/* The rects the last frame drew over the group, in draw order, relative to it; the screen's own background is not one. */
static lv_area_t s_drawn[RECTS_KEPT];
static uint32_t s_drawn_fill[RECTS_KEPT];
static lv_opa_t s_drawn_opacity[RECTS_KEPT];
static int32_t s_drawn_border[RECTS_KEPT];
static int s_drawn_count;

static int rect_draws(void) { return s_drawn_count; }
static const lv_area_t *rect_draw(int k) { return k >= 0 && k < s_drawn_count ? &s_drawn[k] : NULL; }
static uint32_t rect_fill(int k) { return k >= 0 && k < s_drawn_count ? s_drawn_fill[k] : 0; }

/* How many of the last frame's rects over the group are filled opaque, as a lit cell is and a dim one is not. */
static int opaque_draws(void)
{
    int opaque = 0;
    for (int k = 0; k < s_drawn_count; k++) opaque += s_drawn_opacity[k] >= LV_OPA_COVER;
    return opaque;
}

static void rects_over_group(void)
{
    s_drawn_count = 0;
    lv_display_t *display = lv_display_get_default();
    int32_t right = lv_display_get_horizontal_resolution(display) - 1, bottom = lv_display_get_vertical_resolution(display) - 1;
    for (int k = 0; k < s_rects && k < RECTS_KEPT; k++) {
        const lv_area_t *a = &s_rect[k];
        if ((a->x1 <= 0 && a->y1 <= 0 && a->x2 >= right && a->y2 >= bottom) || !overlaps(a, &s_group)) continue;
        s_drawn_fill[s_drawn_count] = s_fill[k];
        s_drawn_opacity[s_drawn_count] = s_opacity[k];
        s_drawn_border[s_drawn_count] = s_border[k];
        s_drawn[s_drawn_count++] = relative(a);
    }
}

/* A whole frame drawn: what it paints over group `id` (rect_draw()); -1 when the group is not shown. */
static int frame_over(const char *id)
{
    if (!group_at(id)) return -1;
    lumilang_redraw();
    s_rects = 0;
    rig_run(rig_now() + 5);
    rects_over_group();
    return rect_draws();
}

/* The areas marked since inv_reset(), relative to the group. */
static void inv_reset(void) { rig_inv_reset(); }
static int inv_areas(void) { return rig_inv_areas() < RIG_INV_KEPT ? rig_inv_areas() : RIG_INV_KEPT; }

/* The `k`th area marked since inv_reset(), on the screen; false past the kept ones. */
static bool marked_at(int k, lv_area_t *area)
{
    int32_t corners[4];
    if (!rig_inv_area(k, corners)) return false;
    *area = (lv_area_t) { corners[0], corners[1], corners[2], corners[3] };
    return true;
}

static const lv_area_t *inv_area(int k)
{
    static lv_area_t area;
    if (!marked_at(k, &area)) return NULL;
    area = relative(&area);
    return &area;
}

/* How many marked areas take the whole group, which a change of one child never needs. */
static int inv_wholes(void)
{
    int wholes = 0;
    lv_area_t area;
    for (int k = 0; k < inv_areas(); k++) wholes += marked_at(k, &area) && within(&s_group, &area);
    return wholes;
}

/* A load of `doc` with `state` and the frame after it, whose rects over the group rect_draw() then reads. */
typedef struct {
    int built;
} render_t;

static render_t render(const char *doc, const char *state, lumilang_report_t *report)
{
    int before = lumilang_builds_debug();
    s_rects = 0;
    rig_load(doc, state, report);
    rects_over_group();
    return (render_t) { lumilang_builds_debug() - before };
}

static bool rebuilt(const render_t *r) { return r->built > 0; }

/* 14 cells, 10 px apart in a 20x140 group: cell i is centred at y = 140 - 10i - 5. */
#define CELL_DOC(LIT) \
    "{\"lumilang\":1,\"classes\":{\"lit\":{\"background-color\":\"ok\"}," \
    "\"dim\":{\"background-color\":\"ok\",\"background-opacity\":25}}," \
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":20,\"height\":140," \
    "\"binding\":{\"level\":{\"$\":\"lvl\"}},\"children\":[" \
    "{\"type\":\"repeat\",\"count\":14,\"children\":[" \
    "{\"type\":\"box\",\"width\":14,\"height\":8," \
    "\"at\":{\"x\": 50, \"y\": \"{100 - (i + 0.5) * 100 / 14}\"}," \
    "\"class\":\"{" LIT " ? 'lit' : 'dim'}\"}]}]}]}}"

static const char *DOC_LEVEL = CELL_DOC("level > i");
/* Cell i is lit while bit i of `lvl` is set: any scatter of cells can flip at once. */
static const char *DOC_BITS = CELL_DOC("floor(level / pow(2, i)) % 2 == 1");

static int32_t cell_top(int i) { return 140 - 10 * i - 5 - 4; }
static int32_t cell_bottom(int i) { return cell_top(i) + 7; }

static bool covers_row(const lv_area_t *a, int i) { return a->y1 <= cell_top(i) && a->y2 >= cell_bottom(i); }

static bool touches_row(const lv_area_t *a, int i) { return a->y1 <= cell_bottom(i) && a->y2 >= cell_top(i); }

/* Which cells the marked areas cover; true if one touches a cell outside lo..hi. */
static bool invalidated_cells(bool covered[14], int lo, int hi)
{
    bool stray = false;
    for (int k = 0; k < inv_areas(); k++) {
        const lv_area_t *a = inv_area(k);
        for (int i = 0; i < 14; i++) {
            if (covers_row(a, i)) covered[i] = true;
            if (touches_row(a, i) && (i < lo || i > hi)) stray = true;
        }
    }
    return stray;
}

/* A fresh world with `doc` loaded under `state`; false when it shows no group `meter`. */
static bool meter_laid_out(const char *doc, const char *state)
{
    lumilang_report_t report;
    world();
    render(doc, state, &report);
    return group_at("meter");
}

static void a_group_is_one_record_that_draws_its_cells(void)
{
    bool shown = meter_laid_out(DOC_LEVEL, "{\"lvl\":5}");
    start("a `shapes` group of 14 cells is one record and none for the cells");
    int inside = 0;
    lumilang_dump_record_t row;
    for (int index = 0; shown && rig_row(index, &row); index++)
        inside += !(row.id && !strcmp(row.id, "meter")) && within(&row.area, &s_group);
    if (!shown) broke("no record with id 'meter'");
    else if (inside) broke("%d record(s) inside the group, want 0", inside);
    else passed();
    if (!shown) return;
    start("and draws all 14 cells itself");
    if (frame_over("meter") != 14) broke("drew %d rectangles, want 14", rect_draws());
    else passed();
}

static void a_relit_run_invalidates_only_its_cells(void)
{
    lumilang_report_t rep;
    if (!meter_laid_out(DOC_LEVEL, "{\"lvl\":5}")) return;
    inv_reset();
    render_t r = render(DOC_LEVEL, "{\"lvl\":8}", &rep);
    start("a level change patches the group without a rebuild");
    if (rebuilt(&r)) broke("rebuilt: %d screen(s) built", r.built);
    else passed();

    start("cells 5..7 relight: the marked areas cover them and no other cell");
    int n = inv_areas();
    bool covered[14] = { false }, stray = invalidated_cells(covered, 5, 7);
    if (n == 0 || !covered[5] || !covered[6] || !covered[7] || stray)
        broke("%d area(s); 5/6/7 covered %d/%d/%d; another cell touched: %d", n, covered[5], covered[6], covered[7], stray);
    else passed();

    start("never the whole group");
    if (inv_wholes()) broke("%d whole-group area(s)", inv_wholes());
    else passed();

    start("the frame after, drawing only those areas, redraws only the relit cells");
    if (rect_draws() != 3) broke("drew %d rectangles, want 3", rect_draws());
    else passed();
}

static void a_scatter_stays_within_the_area_budget(void)
{
    lumilang_report_t rep;
    if (!meter_laid_out(DOC_BITS, "{\"lvl\":0}")) return;
    inv_reset();
    /* 0b01010101010101: cells 0, 2, 4, ... 12 relight, none adjacent. */
    render(DOC_BITS, "{\"lvl\":5461}", &rep);
    int n = inv_areas();
    start("seven scattered cells relight in at most 4 marked areas");
    if (n < 1 || n > 4) broke("%d area(s)", n);
    else passed();
    start("and between them the areas still cover every relit cell");
    bool all = true;
    for (int i = 0; i < 14; i += 2) {
        bool hit = false;
        for (int k = 0; k < n; k++) hit |= covers_row(inv_area(k), i);
        all &= hit;
    }
    if (!all) broke("a relit cell lies outside every marked area");
    else passed();
}

static void an_unrelated_key_invalidates_nothing(void)
{
    lumilang_report_t rep;
    if (!meter_laid_out(DOC_LEVEL, "{\"lvl\":5}")) return;
    inv_reset();
    render_t r = render(DOC_LEVEL, "{\"lvl\":5,\"noise\":1}", &rep);
    start("a key the group never reads changes nothing on the glass");
    if (rebuilt(&r) || inv_areas() || inv_wholes()) broke("rebuilt %d, %d area(s), %d whole", rebuilt(&r), inv_areas(), inv_wholes());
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
        "\"at\":{\"x\": 50, \"y\": \"{100 - (i + 0.5) * 100 / 14}\"},"
        "\"class\":[\"cell\", \"{lvl > i ? 'lit' : 'wide'}\"]}]}]}]}}";
    if (!meter_laid_out(doc, "{\"lvl\":5}")) return;
    inv_reset();
    render(doc, "{\"lvl\":4}", &rep);
    int widest = 0;
    for (int k = 0; k < inv_areas(); k++) {
        const lv_area_t *a = inv_area(k);
        if (a->x2 - a->x1 + 1 > widest) widest = a->x2 - a->x1 + 1;
    }
    start("cell 4 takes the class stating width 18: its area grows to it");
    if (widest < 18) broke("widest marked area %d px, want 18", widest);
    else passed();
}

/* The same cells as boxes of a column: an expr condition in a repeat with no `binding` patches in its own instance. */
static void a_widget_condition_reads_its_instance(void)
{
    lumilang_report_t rep;
    const char *doc =
        "{\"lumilang\":1,\"classes\":{\"lit\":{\"background-color\":\"ok\"},\"dim\":{\"background-opacity\":25}},"
        "\"root\":{\"type\":\"col\",\"id\":\"meter\",\"children\":[{\"type\":\"repeat\",\"count\":4,\"children\":["
        "{\"type\": \"box\", \"id\": \"c\", \"width\": 20, \"height\": 10, \"class\": \"{lvl > i ? 'lit' : 'dim'}\"}]}]}}";
    world();
    render(doc, "{\"lvl\":4}", &rep);
    frame_over("meter");
    int lit = opaque_draws();
    render(doc, "{\"lvl\":1}", &rep);
    frame_over("meter");
    int after = opaque_draws();
    start("a box's expr class in a bindingless repeat is re-read per instance: cells 1..3 go dim, one lit cell left");
    if (lit != 4 || after != 1) broke("lit cells drawn %d, then %d; want 4, then 1", lit, after);
    else passed();
}

/* Expressions in a group's points and boxes, shared by text and by template. */
#define EXPR_DOC(K) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200," \
    "\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"binding\":{\"yaw\":{\"$\":\"y\"}}," \
    "\"children\":[{\"type\":\"polygon\",\"points\":[[\"{50+25*cos(" K "-yaw)}\",10],[\"{50+25*cos(" K "-yaw)}\",90]," \
    "[\"{50+27*cos(60-yaw)}\", 50]]},{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\"," \
    "\"at\":{\"x\": \"{yaw / 4}\", \"y\": 50}}]}]}}"

/* @req UI-44 @req DEV-22: replacing a document gives back its compiled expressions, templates and names. */
static void a_replaced_document_gives_back_its_expressions(void)
{
    lumilang_report_t rep;
    world();
    render("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &rep);
    int p0 = lumilang_expr_debug_count(), n0 = lumilang_value_debug_keys_live();
    render(EXPR_DOC("58"), "{\"y\":10}", &rep);
    int p1 = lumilang_expr_debug_count(), n = lumilang_value_debug_keys_live();
    start("one document: two line compiles for three coordinates and one name");
    if (p1 - p0 != 2 || n - n0 != 1) broke("compiles %d, names %d", p1 - p0, n - n0);
    else passed();
    render(EXPR_DOC("61"), "{\"y\":10}", &rep);
    render(EXPR_DOC("58"), "{\"y\":20}", &rep);
    render("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &rep);
    n = lumilang_value_debug_keys_live();
    start("three replacements later, an empty screen holds no entry or name");
    if (lumilang_expr_debug_count() != p0 || n != n0) broke("compiles %d, names %d left", lumilang_expr_debug_count() - p0, n - n0);
    else passed();
}

/* A box whose `at` and `hidden` read state, with no other expression: kept as a record, evaluated through a stack copy. */
static const char *DOC_REC =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,"
    "\"binding\":{\"py\":{\"$\":\"y\"},\"hide\":{\"$\":\"off\"}},\"children\":["
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\": 50, \"y\": \"{py}\"},"
    "\"hidden\":\"{hide == 1}\"},"
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":10,\"y\":10}}]}]}}";

static bool one_covers(int32_t y1, int32_t y2)
{
    for (int k = 0; k < inv_areas(); k++) {
        const lv_area_t *a = inv_area(k);
        if (a->y1 <= y1 && a->y2 >= y2) return true;
    }
    return false;
}

/* @req UI-59: a record that reads state invalidates where it was and where it goes, and nothing when hidden stays hidden. */
static void a_record_that_reads_invalidates_old_and_new(void)
{
    lumilang_report_t rep;
    if (!meter_laid_out(DOC_REC, "{\"y\":20,\"off\":0}")) { start("the record group builds"); broke("no record with id 'meter'"); return; }
    inv_reset();
    render_t r = render(DOC_REC, "{\"y\":70,\"off\":0}", &rep);
    start("a record's moved box invalidates its old area and its new one, patched");
    if (rebuilt(&r) || !one_covers(16, 23) || !one_covers(66, 73) || inv_wholes())
        broke("rebuilt %d; old %d new %d; %d whole", rebuilt(&r), one_covers(16, 23), one_covers(66, 73), inv_wholes());
    else passed();
    inv_reset();
    render(DOC_REC, "{\"y\":70,\"off\":1}", &rep);
    start("hidden, it invalidates the area it painted");
    if (!one_covers(66, 73)) broke("%d area(s), none over 66..73", inv_areas());
    else passed();
    start("and is not drawn: the static box alone");
    if (frame_over("meter") != 1) broke("drew %d rectangles, want 1", rect_draws());
    else passed();
    inv_reset();
    render(DOC_REC, "{\"y\":40,\"off\":1}", &rep);
    start("hidden and moved, it invalidates nothing");
    if (inv_areas() || inv_wholes()) broke("%d area(s), %d whole", inv_areas(), inv_wholes());
    else passed();
    inv_reset();
    render(DOC_REC, "{\"y\":40,\"off\":0}", &rep);
    start("shown again, it invalidates where it now is");
    if (!one_covers(36, 43)) broke("%d area(s), none over 36..43", inv_areas());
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
    if (!meter_laid_out(DOC_REC, "{\"y\":20,\"off\":0}")) return;
    uint32_t from[LUMILANG_THEME_MAX], to[LUMILANG_THEME_MAX];
    lumilang_theme_cfg_t was = *lumilang_theme_cfg();
    int n = theme_rgbs(from);
    lumilang_theme_set(was.direction, was.seed, was.mode == LUMILANG_MODE_LIGHT ? LUMILANG_MODE_DARK : LUMILANG_MODE_LIGHT, was.display,
                    was.palette);
    theme_rgbs(to);
    uint32_t ok_now = lv_color_to_u32(lumilang_token("ok")) & 0xffffffu;
    lumilang_retheme(from, to, n);
    int drawn = frame_over("meter");
    start("both boxes are drawn in the new theme's `ok`");
    if (drawn != 2 || rect_fill(0) != ok_now || rect_fill(1) != ok_now)
        broke("%d rect(s), %06x %06x, want %06x", drawn, (unsigned) rect_fill(0), (unsigned) rect_fill(1), (unsigned) ok_now);
    else passed();
    lumilang_theme_set(was.direction, was.seed, was.mode, was.display, was.palette);
}

/* @req UI-61: a theme that moves no colour (a retained one sent again) builds, marks and draws nothing. */
static void a_theme_that_moves_no_colour_redraws_nothing(void)
{
    if (!meter_laid_out(DOC_REC, "{\"y\":20,\"off\":0}")) return;
    uint32_t colours[LUMILANG_THEME_MAX];
    int count = theme_rgbs(colours), builds = lumilang_builds_debug();
    inv_reset();
    s_rects = 0;
    bool rebuilding = lumilang_retheme(colours, colours, count);
    rig_run(rig_now() + 5);
    start("a theme that moves no colour builds, marks and draws nothing");
    if (rebuilding || lumilang_builds_debug() != builds || inv_areas() || s_rects)
        broke("rebuilding %d, %d build(s), %d area(s), %d rect(s)", rebuilding, lumilang_builds_debug() - builds, inv_areas(), s_rects);
    else passed();
}

/* Five boxes from a repeat, kept as records: `at` reads `i`, `hidden` reads `i` against a bound value; the group's height
 * is a state key's. */
static const char *DOC_REP =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":20,\"height\":\"{gh}\",\"binding\":{\"lvl\":{\"$\":\"lvl\"}},\"children\":["
    "{\"type\":\"repeat\",\"count\":5,\"children\":[{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\","
    "\"at\":{\"x\": 50, \"y\": \"{10 + i * 20}\"},\"hidden\":\"{lvl <= i}\"}]}]}]}}";

/* Whether the k-th rectangle drawn is centred `pct` percent down a group `h` px high. */
static bool drawn_at(int k, int pct, int h)
{
    const lv_area_t *a = rect_draw(k);
    int32_t want = pct * h / 100;
    return a && (a->y1 + a->y2) / 2 >= want - 1 && (a->y1 + a->y2) / 2 <= want + 1;
}

/* Whether the frame painted `n` rectangles, the k-th at row 10 + 20k percent of `h`. */
static bool drawn_rows(int n, int h)
{
    bool at = rect_draws() == n;
    for (int k = 0; at && k < n; k++) at = drawn_at(k, 10 + 20 * k, h);
    return at;
}

/* A box at the group's bound radius, half its shorter side, across a group whose height is a state key's. */
#define RADIUS_DOC(HEIGHT) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":" HEIGHT ",\"binding\":{\"r\":\"{floor(min(w, h) / 2)}\"},\"children\":[" \
    "{\"type\":\"box\",\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\":\"{r * 100 / w}\",\"y\":50}}]}]}}"

static const char *DOC_RADIUS = RADIUS_DOC("\"{gh}\"");

/* Whether the frame painted one rectangle, centred `x` px from the group's left edge. */
static bool drawn_once_at(int32_t x)
{
    const lv_area_t *area = rect_draw(0);
    return rect_draws() == 1 && area && (area->x1 + area->x2) / 2 >= x - 1 && (area->x1 + area->x2) / 2 <= x + 1;
}

/* @req UI-31: a group's `binding` reads its laid-out size as `w` and `h`, never a state key, and again once a patch resizes
 * it. */
static void a_binding_reads_the_group_size(void)
{
    lumilang_report_t report;
    if (!meter_laid_out(DOC_RADIUS, "{\"gh\":60}")) { start("the radius group builds"); broke("no record with id 'meter'"); return; }
    frame_over("meter");
    start("a binding of half the shorter side, 100 x 60 px: the box sits 30 px in");
    if (!drawn_once_at(30)) broke("%d rect(s), the first centred at x %d", rect_draws(), rect_draw(0) ? (int) ((rect_draw(0)->x1 + rect_draw(0)->x2) / 2) : -1);
    else passed();
    render(DOC_RADIUS, "{\"gh\":40}", &report);
    frame_over("meter");
    start("resized to 40 px high by a patch, the binding reads it: 20 px in");
    if (!drawn_once_at(20)) broke("%d rect(s), the first centred at x %d", rect_draws(), rect_draw(0) ? (int) ((rect_draw(0)->x1 + rect_draw(0)->x2) / 2) : -1);
    else passed();
    uint32_t reads_before, reads_after, points_evaluated;
    world();
    lumilang_eval_debug_counts(&reads_before, &points_evaluated);
    render(RADIUS_DOC("60"), "{\"w\":7,\"h\":9}", &report);
    lumilang_eval_debug_counts(&reads_after, &points_evaluated);
    start("a binding of the group's size reads no state key, before its first layout as after");
    if (reads_after != reads_before) broke("%u state key(s) read", (unsigned) (reads_after - reads_before));
    else passed();
}

/* @req UI-59: a repeat's instances kept as records still read their own `i`, at a patch and after a resize. */
static void repeat_records_read_their_instance(void)
{
    lumilang_report_t rep;
    if (!meter_laid_out(DOC_REP, "{\"lvl\":5,\"gh\":100}")) { start("the repeat group builds"); broke("no record with id 'meter'"); return; }
    frame_over("meter");
    start("five instances, each at its own i");
    if (!drawn_rows(5, 100)) broke("%d rect(s), or one off its row", rect_draws());
    else passed();
    inv_reset();
    render(DOC_REP, "{\"lvl\":3,\"gh\":100}", &rep);
    start("instances 3 and 4 hide: the marked areas cover their rows, no other");
    bool rows = one_covers(66, 73) && one_covers(86, 93) && !one_covers(6, 13) && !one_covers(26, 33) && !one_covers(46, 53);
    if (!rows) broke("%d area(s)", inv_areas());
    else passed();
    render_t r = render(DOC_REP, "{\"lvl\":3,\"gh\":200}", &rep);
    frame_over("meter");
    start("resized to 200 px by a patch, the three shown re-place by their own i");
    if (rebuilt(&r) || !drawn_rows(3, 200)) broke("rebuilt %d; %d rect(s), or one off its row", rebuilt(&r), rect_draws());
    else passed();
}

/* One shape stating every default, against the same shape stating none; `CLASSES` more classes, `SHAPE` the shape. */
#define DEF_DOC(CLASSES, SHAPE) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}" CLASSES "},\"root\":{\"type\":\"box\",\"width\":200," \
    "\"height\":200,\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":40,\"height\":100,\"children\":[" SHAPE \
    ",{\"type\":\"repeat\",\"count\":2,\"children\":[" SHAPE "]}]}]}}"
#define STATED "{\"type\":\"box\",\"at\":[50,50],\"width\":\"100%\",\"height\":\"fill\",\"class\":\"c\"}"
#define BARE   "{\"type\":\"box\",\"class\":\"c\"}"

/* The `count` areas `area_at` gives, "x1,y1,x2,y2;" each: the rects the last frame drew over the group, or the areas marked. */
static void areas_listed(char *out, size_t cap, int count, const lv_area_t *(*area_at)(int))
{
    *out = '\0';
    for (int index = 0, at = 0; index < count && (size_t) at < cap; index++) {
        const lv_area_t *area = area_at(index);
        at += snprintf(out + at, cap - (size_t) at, "%d,%d,%d,%d;", (int) area->x1, (int) area->y1, (int) area->x2, (int) area->y2);
    }
}

/* The rects a whole frame paints over the group under `state`, after a patch to `then` unless NULL. */
static void drawn_boxes(const char *doc, const char *state, const char *then, char *out, size_t cap)
{
    lumilang_report_t report;
    *out = '\0';
    if (!meter_laid_out(doc, state)) return;
    if (then) render(doc, then, &report);
    frame_over("meter");
    areas_listed(out, cap, rect_draws(), rect_draw);
}

/* A claim records do more work for than SPEC needs (a records gap): WAIT, unless LUMILANG_WAITING=1 runs it. */
static bool waiting(const char *claim)
{
    if (getenv("LUMILANG_WAITING")) return false;
    printf("  WAIT  %s (a records gap, display-fleet#4178); LUMILANG_WAITING=1 runs it\n", claim);
    return true;
}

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

/* A polygon whose class a binding picks, beside a box another binding moves and one whose height a binding sets. */
static const char *DOC_INK =
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"},\"hot\":{\"stroke-color\":\"ok\"},\"cold\":{\"stroke-color\":\"cool\"}},"
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"binding\":{\"temp\":{\"$\":\"t\"},\"py\":\"{y}\","
    "\"tall\":\"{h}\"},\"children\":["
    "{\"type\":\"polygon\",\"width\":20,\"height\":20,\"at\":[20,20],\"points\":[[0,0],[100,0],[100,100]],"
    "\"class\":\"{temp > 5 ? 'hot' : 'cold'}\"},"
    "{\"type\": \"box\", \"width\": 10, \"height\": 10, \"class\": \"c\", \"at\": {\"x\": 80, \"y\": \"{py}\"}},"
    "{\"type\": \"box\", \"width\": 10, \"height\": \"{tall}\", \"class\": \"c\", \"at\": [50, 50]}]}]}}";

/* @req UI-59: a child repaints only when what it paints changed, and a side past 16 bits still draws. */
static void records_repaint_only_what_changed(void)
{
    lumilang_report_t report;
    if (!meter_laid_out(DOC_INK, "{\"t\":1,\"y\":70,\"h\":10}")) { start("the ink group builds"); broke("no record with id 'meter'"); return; }
    inv_reset();
    render(DOC_INK, "{\"t\":2,\"y\":30,\"h\":10}", &report);
    start("a moved box and an unchanged class: nothing over the polygon is marked");
    bool polygon = false;
    for (int k = 0; k < inv_areas(); k++) polygon |= inv_area(k)->x1 < 30 && inv_area(k)->y1 < 30;
    if (polygon || !one_covers(26, 33)) broke("polygon touched %d; box's new row covered %d", polygon, one_covers(26, 33));
    else passed();
    render(DOC_INK, "{\"t\":2,\"y\":30,\"h\":70000}", &report);
    frame_over("meter");
    bool tall = false;
    for (int k = 0; k < rect_draws(); k++) tall |= rect_draw(k)->y1 <= 0 && rect_draw(k)->y2 >= 99;
    start("a box 70,000 px high covers the group, not a 16-bit remainder of it");
    if (!tall) broke("%d rect(s), none over the whole group", rect_draws());
    else passed();
}

/* Two instances of one component whose group reads its own param: one compile, a name resolved per scope. */
static const char *DOC_TWO_DOTS =
    "{\"lumilang\":1,\"id\":\"t\",\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"components\":{\"dot\":{\"params\":"
    "{\"x\":50},\"root\":{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":20,\"children\":[{\"type\":\"box\","
    "\"width\":10,\"height\":10,\"class\":\"c\",\"at\":{\"x\": \"{x}\", \"y\": 50}}]}}},\"root\":{\"type\":\"col\","
    "\"children\":[{\"type\":\"dot\",\"id\":\"a\",\"x\":20},{\"type\":\"dot\",\"id\":\"b\",\"x\":80}]}}";

/* The horizontal centre of the one box group `id` draws, relative to the group, or -1. */
static int32_t box_centre_x(const char *id)
{
    if (frame_over(id) != 1) return -1;
    return (rect_draw(0)->x1 + rect_draw(0)->x2) / 2;
}

/* @req UI-58 @req UI-84: a name an expression reads resolves in its instance's scope, though both share a compile. */
static void each_instance_reads_its_own_param(void)
{
    lumilang_report_t report;
    world();
    render(DOC_TWO_DOTS, NULL, &report);
    int32_t a = box_centre_x("a"), b = box_centre_x("b");   /* an instance's root takes its id */
    start("instance a's box sits at its x 20, b's at its x 80: 60 px apart in groups 100 wide");
    if (a < 0 || b < 0 || b - a < 58 || b - a > 62) broke("a at %d, b at %d", (int) a, (int) b);
    else passed();
}

/* Instances of one component whose boxes read the same text three times and another once. */
static const char *DOC_TWIN_TEXTS =
    "{\"lumilang\":1,\"id\":\"t\",\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"components\":{\"dot\":{\"params\":"
    "{\"x\":50},\"root\":{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\": \"box\", \"width\": 10, \"height\": 10, \"class\": \"c\", \"at\": {\"x\": \"{x * 1}\", \"y\": \"{x * 1}\"}},"
    "{\"type\": \"box\", \"width\": 10, \"height\": 10, \"class\": \"c\", \"at\": {\"x\": \"{x * 1}\", \"y\": \"{100 - x}\"}}"
    "]}}},\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"dot\",\"id\":\"a\",\"x\":20},{\"type\":\"dot\",\"id\":\"b\",\"x\":80}]}}";

/* A text read by several template nodes, in several instances, is compiled once; a replaced document gives its
 * compiles back: the world after it holds the heap the world before it held. @req UI-58 @req DEV-22 */
static void one_compile_per_text(void)
{
    lumilang_report_t report;
    cmp_heap_t heap;
    world();
    cmp_heap_read(&heap);
    long held_before = (long) heap.live;
    render(DOC_TWIN_TEXTS, NULL, &report);
    int drawn_a = frame_over("a"), drawn_b = frame_over("b");
    int texts = lumilang_scope_debug_compiles();
    start("four template nodes read two texts: two compiles, each instance draws both boxes");
    if (texts != 2 || drawn_a != 2 || drawn_b != 2) broke("%d compiles, a drew %d, b drew %d", texts, drawn_a, drawn_b);
    else passed();
    render("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &report);
    texts = lumilang_scope_debug_compiles();
    world();
    cmp_heap_read(&heap);
    long kept = (long) heap.live - held_before;
    start("a document with no expression, after it, holds no compile");
    if (texts || kept) broke("%d compiles left, %ld B of heap kept past the world before", texts, kept);
    else passed();
}

/* Two polygons whose corners read `k`: one at rows 10..20 that also reads the device key `t`, one at rows 80..90 hidden
 * while `h` is 1. Seven coordinates read state; button `t1` writes the device key `u`, `t20` writes `t`; a column puts
 * the buttons below the group, where a finger reaches each. */
static const char *DOC_PTS =
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"}},\"root\":{\"type\":\"col\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[\"{k + t}\", 10],[\"{k + t + 10}\", 10],"
    "[\"{k + t + 10}\", 20],[\"{k + t}\", 20]]},"
    "{\"type\":\"polygon\",\"class\":\"p\",\"hidden\":\"{h == 1}\",\"points\":[[\"{k}\", 80],"
    "[\"{k + 10}\", 80],[\"{k + 10}\", 90]]}]},"
    "{\"type\":\"box\",\"id\":\"t1\",\"width\":20,\"height\":20,\"on\":{\"tap\":{\"set\":{\"u\":1}}}},"
    "{\"type\":\"box\",\"id\":\"t20\",\"width\":20,\"height\":20,\"on\":{\"tap\":{\"set\":{\"t\":20}}}}]}}";

/* Whether one marked area covers the inside of the box x1..x2, y1..y2, relative to the group. */
static bool one_covers_box(int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    for (int k = 0; k < inv_areas(); k++) {
        const lv_area_t *a = inv_area(k);
        if (a->x1 <= x1 && a->x2 >= x2 && a->y1 <= y1 && a->y2 >= y2) return true;
    }
    return false;
}

/* A tap on the centre of the shown record `id`; false when none is shown. */
static bool tap_on(const char *id)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return false;
    rig_tap((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2);
    return true;
}

/* What one patch to `state` cost: state keys looked up past the memo, and point coordinates evaluated. */
static void patch_costs(const char *state, uint32_t *reads, uint32_t *evals, render_t *r)
{
    lumilang_report_t report;
    uint32_t reads_before, evals_before;
    lumilang_eval_debug_counts(&reads_before, &evals_before);
    inv_reset();
    *r = render(DOC_PTS, state, &report);
    lumilang_eval_debug_counts(reads, evals);
    *reads -= reads_before;
    *evals -= evals_before;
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
    if (!tap_on("t1")) { start("the buttons build"); broke("no t1"); return; }
    patch_costs("{\"k\":50,\"h\":0}", &reads, &evals, &r);
    start("with a device-written key held, still once a patch");
    if (rebuilt(&r) || evals != 7 || reads > 3 + 3 || !one_covers_box(51, 11, 59, 19))
        broke("rebuilt %d, %u evaluation(s), %u state read(s), moved %d", rebuilt(&r), (unsigned) evals, (unsigned) reads,
              one_covers_box(51, 11, 59, 19));
    else passed();
    inv_reset();
    start("a device key written next, the polygon reads its value");
    if (!tap_on("t20") || !one_covers_box(71, 11, 79, 19)) broke("%d area(s), none over 71..79", inv_areas());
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
    "{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[\"{g.time.hour}\", 10],"
    "[\"{g.time.hour + 8}\", 10],[\"{g.time.hour}\", 20]]}]}]}}";

static void a_moved_global_reads_its_shape(void)
{
    uint32_t reads_before, evals_before, reads, evals;
    lumilang_value_set_number("g.time.hour", 10);
    if (!meter_laid_out(DOC_GLOBAL, "{\"o\":1}")) return;
    inv_reset();
    lumilang_eval_debug_counts(&reads_before, &evals_before);
    lumilang_value_set_number("g.time.hour", 30);
    int applied = lumilang_values_apply();
    rig_run(rig_now() + 5);
    lumilang_eval_debug_counts(&reads, &evals);
    start("a moved global its polygon reads patches it: the polygon is read again and drawn where it now is");
    if (applied != 1 || evals - evals_before != 3 || !one_covers_box(31, 11, 37, 19))
        broke("apply %d, %u evaluation(s), covered %d", applied, (unsigned) (evals - evals_before), one_covers_box(31, 11, 37, 19));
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
    start("shown, it is evaluated and marks where it now is, the shape whose keys stayed not read (#1608)");
    if (rebuilt(&r) || evals != 3 || !one_covers_box(41, 81, 49, 89))
        broke("rebuilt %d, %u evaluation(s), covered %d", rebuilt(&r), (unsigned) evals, one_covers_box(41, 81, 49, 89));
    else passed();
}

/* g.uptime is the clock since boot and the rig's clock never goes back, so a ticking document names the tick it
 * changes at: `LOADED` + 100 ms. */
static uint32_t s_loaded;

/* A box whose `width` reads state and whose `y` reads `g.uptime`: 100 ms after the load it jumps from 20 % to 70 %. */
#define DOC_TICK \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[" \
    "{\"type\":\"box\",\"class\":\"c\",\"width\":\"{w}\",\"height\":10," \
    "\"at\":{\"x\": 50, \"y\": \"{g.uptime >= %u ? 70 : 20}\"}}]}]}}"

/* The clock run to `ms` after the load, its frames drawn; the state keys read past the memo meanwhile. */
static uint32_t tick_frame(uint32_t ms)
{
    uint32_t reads_before, reads_after, points_evaluated;
    inv_reset();
    lumilang_eval_debug_counts(&reads_before, &points_evaluated);
    rig_run(s_loaded + ms);
    lumilang_eval_debug_counts(&reads_after, &points_evaluated);
    return reads_after - reads_before;
}

/* @req UI-59: a frame re-reads only the sides `g.uptime` feeds: a box's `y` moves it, its state-read `width` is its box's. */
static void a_frame_reads_only_what_tick_feeds(void)
{
    lumilang_report_t report;
    char doc[512];
    world();
    s_loaded = rig_now();
    snprintf(doc, sizeof doc, DOC_TICK, (unsigned) (s_loaded + 100));
    render(doc, "{\"w\":10}", &report);
    if (!group_at("meter")) { start("the tick group builds"); broke("no record with id 'meter'"); return; }
    uint32_t reads = tick_frame(200);
    start("a frame moves the box from y 20 % to 70 % and reads no state key");
    if (reads || !one_covers_box(46, 16, 53, 23) || !one_covers_box(46, 66, 53, 73))
        broke("%u state read(s); old covered %d, new %d", (unsigned) reads, one_covers_box(46, 16, 53, 23), one_covers_box(46, 66, 53, 73));
    else passed();
    reads = tick_frame(233);
    start("a frame that lands it on the same pixels marks nothing");
    if (reads || inv_areas() || inv_wholes()) broke("%u read(s), %d area(s)", (unsigned) reads, inv_areas());
    else passed();
    inv_reset();
    render(doc, "{\"w\":20}", &report);
    start("a patch still re-reads the width: the box widens to 20 px where it stands, repainting the sides it gained");
    if (!one_covers_box(41, 66, 46, 73) || !one_covers_box(53, 66, 58, 73))
        broke("%d area(s), not over both 41..46 and 53..58 x 66..73", inv_areas());
    else passed();
    reads = tick_frame(266);
    start("and the next frame keeps that width");
    if (reads || inv_areas()) broke("%u read(s), %d area(s)", (unsigned) reads, inv_areas());
    else passed();
}

/* `width` reads the clock (10 px, then 30 px 100 ms after the load), `y` reads state; `hidden` reads it too (shown at
 * 300 ms), and the gradient keeps the box a shape of its own, whose box a hidden read skips. */
#define DOC_TICK_SIDE \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"},\"g\":{\"background-color\":\"ok\",\"gradient-to\":\"danger\"}}," \
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[" \
    "{\"type\": \"box\", \"class\": \"c\", \"width\": \"{g.uptime >= %u ? 30 : 10}\", \"height\": 10, \"at\": {\"x\": 50, \"y\": \"{y}\"}}," \
    "{\"type\": \"box\", \"class\": \"g\", \"hidden\": \"{g.uptime < %u}\", \"width\": \"{w}\", \"height\": 10, \"at\": [50, 80]}]}]}}"

/* @req UI-59: a side that reads the clock is read on a frame; a hidden shape the clock shows reads its box whole. */
static void a_frame_reads_a_ticking_side_and_a_shown_box(void)
{
    lumilang_report_t report;
    char doc[640];
    world();
    s_loaded = rig_now();
    snprintf(doc, sizeof doc, DOC_TICK_SIDE, (unsigned) (s_loaded + 100), (unsigned) (s_loaded + 300));
    render(doc, "{\"y\":20,\"w\":10}", &report);
    if (!group_at("meter")) { start("the tick group builds"); broke("no record with id 'meter'"); return; }
    tick_frame(200);
    start("a frame widens the box whose width reads the clock from 10 to 30 px");
    if (!one_covers_box(36, 16, 63, 23)) broke("%d area(s), none over 36..63 x 16..23", inv_areas());
    else passed();
    render(doc, "{\"y\":20,\"w\":40}", &report);
    tick_frame(400);
    start("a box hidden through a patch of its width shows at that width on the frame the clock shows it");
    if (!one_covers_box(31, 76, 68, 83)) broke("%d area(s), none over 31..68 x 76..83", inv_areas());
    else passed();
}

/* Polygon A's class reads `v`, B's reads `k` past 50; both points read `k`. */
static const char *DOC_PICKS =
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"},\"q\":{\"fill-color\":\"danger\"}},"
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
    "{\"type\":\"polygon\",\"class\":[\"p\", \"{v == 1 ? 'q' : ''}\"],"
    "\"points\":[[\"{k}\", 10], [\"{k + 10}\", 10], [\"{k + 10}\", 20]]},"
    "{\"type\":\"polygon\",\"class\":[\"p\", \"{k > 50 ? 'q' : ''}\"],"
    "\"points\":[[\"{k}\", 80], [\"{k + 10}\", 80], [\"{k + 10}\", 90]]}]}]}}";

static uint32_t picks_patch(const char *state, render_t *r)
{
    lumilang_report_t report;
    uint32_t before = lumilang_class_debug_count();
    inv_reset();
    *r = render(DOC_PICKS, state, &report);
    return lumilang_class_debug_count() - before;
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

/* 16 polygons of one template, their points packed, their class or `hidden` read from `v`; a class stating a width
 * (EXTRA) makes reading a box walk a shape's classes. */
#define REPEAT_DOC(EXTRA, SHAPE) \
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"},\"q\":{\"fill-color\":\"danger\"}" EXTRA "}," \
    "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[" \
    "{\"type\":\"repeat\",\"count\":16,\"children\":[{\"type\":\"polygon\",\"points\":[[45,5],[55,5],[50,15]]," \
    "\"rotate\":\"{i * 22.5}\"," SHAPE "}]}]}]}}"

static uint32_t resolves(const char *doc, const char *state)
{
    lumilang_report_t report;
    uint32_t before = lumilang_class_debug_count();
    render(doc, state, &report);
    return lumilang_class_debug_count() - before;
}

/* @req UI-59: a repeat's instances taking the same branches of their template's class paint from one resolution, and
 * an instance only `hidden` reads keeps its box through a patch. */
static void repeat_instances_share_a_resolution(void)
{
    static const char *picked = REPEAT_DOC("", "\"class\":[\"p\", \"{v > i ? 'q' : ''}\"]");
    static const char *hidden = REPEAT_DOC(",\"w\":{\"width\":10}", "\"class\":\"p\",\"hidden\":\"{i >= v}\"");
    luminode_pack_points = true;
    world();
    uint32_t built = resolves(picked, "{\"v\":8}");
    if (!waiting("16 instances in two branches resolve their class at most once a branch and a pass")) {
        start("16 instances in two branches resolve their class at most once a branch and a pass");
        if (built > 6) broke("%u class resolution(s), want at most 6", (unsigned) built);
        else passed();
    }
    uint32_t patched = resolves(picked, "{\"v\":16}");
    start("eight instances flipping to one branch resolve it once");
    if (patched > 1) broke("%u class resolution(s), want at most 1", (unsigned) patched);
    else passed();
    if (!meter_laid_out(hidden, "{\"v\":16}")) { luminode_pack_points = false; return; }
    patched = resolves(hidden, "{\"v\":4}");
    start("twelve instances hidden by `v` read no box, so walk no class");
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
               "{\"type\":\"polygon\",\"class\":\"{v == 1 ? 'lit' : 'dim'}\","
               "\"points\":[[10,10],[20,10],[20,20]]}]}]}}");
    return d;
}

/* Members compared when `document` (freed here) goes from `v` 0 to 1. */
static uint32_t probes_of_flip(char *document)
{
    lumilang_report_t report;
    if (!meter_laid_out(document, "{\"v\":0}")) { free(document); return UINT32_MAX; }
    uint32_t before = lumilang_class_debug_probes();
    render(document, "{\"v\":1}", &report);
    uint32_t compared = lumilang_class_debug_probes() - before;
    free(document);
    return compared;
}

/* Members compared resolving the flipped class of many_classes(late). */
static uint32_t flip_probes(bool late) { return probes_of_flip(many_classes(late)); }

/* @req UI-8: finding a class costs the same wherever the document's table states it (#1647). */
static void a_class_costs_the_same_anywhere_in_the_table(void)
{
    uint32_t early = flip_probes(false), late = flip_probes(true);
    start("a class flipped after 200 others compares as few names as one stated first");
    if (late > early + 4 || late > 16) broke("%u names compared stated last, %u stated first", (unsigned) late, (unsigned) early);
    else passed();
}

/* Members compared when four repeated polygons, behind 200 unused classes, take a class their value computes: `computed`
 * names one the table has ("lit") or none ("gone"), as a value that adds a number to a text names none. */
static uint32_t computed_class_probes(const char *computed)
{
    size_t cap = 200 * 48 + 1024;
    char *document = malloc(cap), *cursor = document;
    cursor += sprintf(cursor, "{\"lumilang\":1,\"classes\":{");
    for (int class_index = 0; class_index < 200; class_index++) cursor += sprintf(cursor, "\"u%d\":{\"fill-color\":\"fg\"},", class_index);
    cursor += sprintf(cursor, "\"lit\":{\"fill-color\":\"ok\"},\"dim\":{\"fill-color\":\"danger\"}},");
    sprintf(cursor, "\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
               "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":["
               "{\"type\":\"repeat\",\"count\":4,\"children\":[{\"type\":\"polygon\",\"class\":\"{v == 1 ? '%s' : 'dim'}\","
               "\"at\":[\"{i*20}\",10],\"points\":[[10,10],[20,10],[20,20]]}]}]}]}}", computed);
    return probes_of_flip(document);
}

/* @req UI-8: a class name a value computes is found through the table's index, and so is the absence of one: neither
 * walks the 200 classes before it each time an instance is read. */
static void a_computed_class_name_is_found_without_a_walk(void)
{
    uint32_t found = computed_class_probes("lit"), missing = computed_class_probes("gone");
    start("a computed class name, present or absent, compares few names behind 200 others");
    if (found > 64 || missing > 64) broke("%u names compared finding it, %u finding none", (unsigned) found, (unsigned) missing);
    else passed();
}

/* The border a label draws whose class `name` sets 3 (else "calm", 1), behind `pad` unused classes: 32 or more make
 * the table indexed. -1 when it is not shown. */
static int32_t class_border(const char *name, int pad, const char *form)
{
    static char doc[4096];
    lumilang_report_t report;
    int at = snprintf(doc, sizeof doc, "{\"lumilang\":1,\"classes\":{");
    for (int class_index = 0; class_index < pad; class_index++) at += snprintf(doc + at, sizeof doc - (size_t) at, "\"u%d\":{\"border-width\":2},", class_index);
    char class_list[96];
    snprintf(class_list, sizeof class_list, form, name);
    snprintf(doc + at, sizeof doc - (size_t) at, "\"%s\":{\"border-width\":3},\"calm\":{\"border-width\":1}},"
             "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"id\":\"tag\",\"text\":\"P1\",\"class\":%s}]}}",
             name, class_list);
    world();
    render(doc, "{\"level\":1}", &report);
    if (frame_over("tag") < 0) return -1;
    int32_t widest = 0;
    for (int k = 0; k < rect_draws(); k++) widest = s_drawn_border[k] > widest ? s_drawn_border[k] : widest;
    return widest;
}

/* Whether vocabulary word `word` is a name a class may take (lumilang.schema.json $defs/name). */
static bool class_name_ok(const char *word)
{
    return word && *word && strlen(word) <= 32 && word[0] >= 'a' && word[0] <= 'z'
        && strspn(word, "abcdefghijklmnopqrstuvwxyz0123456789_.") == strlen(word) && strcmp(word, "calm");
}

/* How many word-named classes in `form`, behind `pad` others, did not apply; the first 12 named into `names`. */
static int words_missed(int pad, const char *form, int *words, char *names, size_t size)
{
    int missed = 0;
    *words = 0;
    for (int id = LUMIVV_FREE + 1; id < LUMIVV_PX; id++) {
        const char *word = lumilang_value_name(id);
        if (!class_name_ok(word)) continue;
        (*words)++;
        if (class_border(word, pad, form) != 3 && missed++ < 12)
            snprintf(names + strlen(names), size - strlen(names), " %s", word);
    }
    return missed;
}

/* @req UI-8: a class named like a vocabulary word (`warn`, `title`, `fill`) applies as any other name does (#3103). */
static void a_class_named_like_a_word_applies(void)
{
    static const struct { const char *form, *says; } forms[] = {
        {"[\"{level > 0 ? '%s' : 'calm'}\"]", "as a condition in a list"},
        {"\"%s\"", "as a plain name"},
    };
    static char says[sizeof forms / sizeof *forms][2][96];
    for (unsigned form = 0; form < sizeof forms / sizeof *forms; form++)
        for (int pad = 0; pad <= 40; pad += 40) {
            int words;
            char names[256] = "";
            int missed = words_missed(pad, forms[form].form, &words, names, sizeof names);
            snprintf(says[form][pad > 0], sizeof says[form][0], "every vocabulary word names a class %s%s", forms[form].says,
                     pad ? ", 40 classes before it (indexed)" : "");
            start(says[form][pad > 0]);
            if (class_border("alarm", pad, forms[form].form) != 3) broke("the reference class `alarm` did not apply");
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
    for (int triangle = 0; triangle < n; triangle++)
        p += sprintf(p, "%s{\"type\": \"polygon\", \"class\": \"p\", \"points\": [[\"{k + %d}\", 10], [20, 10], [20, 20]]}",
                     triangle ? "," : "", triangle);
    sprintf(p, "]}]}}");
    return d;
}

/* `n` triangles reading `k`, the first half turned by 30 degrees and the rest not turned. */
static char *turned_points(int n)
{
    char *d = malloc((size_t) n * 112 + 512), *p = d;
    p += sprintf(p, "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,"
                    "\"height\":200,\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":100,\"height\":100,\"children\":[");
    for (int triangle = 0; triangle < n; triangle++)
        p += sprintf(p, "%s{\"type\":\"polygon\",\"class\":\"p\",%s\"points\":[[\"{k + %d}\", 10], [20, 10], [20, 20]]}",
                     triangle ? "," : "", triangle < n / 2 ? "\"rotate\":30," : "", triangle);
    sprintf(p, "]}]}}");
    return d;
}

/* @req UI-42: a patch turns 100 shapes by one angle and leaves 100 unturned with one cos and one sin at most, not 200. */
static void a_shared_turn_is_computed_once(void)
{
    lumilang_report_t report;
    char *d = turned_points(200);
    world();
    render(d, "{\"k\":1}", &report);
    uint32_t before = lumilang_value_debug_trig_runs();
    render(d, "{\"k\":2}", &report);
    uint32_t n = lumilang_value_debug_trig_runs() - before;
    world();
    free(d);
    start("200 shapes, half turned by 30 degrees, compute the turn's cos and sin at most once a patch");
    if (n > 2) broke("%u computed", (unsigned) n);
    else passed();
}

/* @req UI-59: 32 turned shapes (packed points, 64 cos and sin keys, past the trig memo's 16) drawn again in four bands
 * project once, so the later bands compute no turn (#3205): each band is a frame of its own over a marked strip. */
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
    bool shown = meter_laid_out(doc, "{}");
    luminode_pack_points = false;
    if (!shown) { start("32 turned shapes project once over four bands"); broke("no group"); return; }
    frame_over("meter");
    uint32_t runs_before = lumilang_value_debug_trig_runs();
    for (int band = 0; band < 4; band++) {
        lv_area_t strip = { s_group.x1, s_group.y1 + band * 25, s_group.x2, s_group.y1 + band * 25 + 24 };
        lv_inv_area(NULL, &strip);
        rig_run(rig_now() + 5);
    }
    uint32_t computed = lumilang_value_debug_trig_runs() - runs_before;
    world();
    start("32 turned shapes drawn again in four bands compute no turn");
    if (computed) broke("%u cos or sin computed", (unsigned) computed);
    else passed();
}

/* Compiles compared building many_points(n), per coordinate. */
static double compile_probes(int n)
{
    lumilang_report_t report;
    char *d = many_points(n);
    uint32_t before = lumilang_expr_debug_probes();
    world();
    render(d, "{\"k\":1}", &report);
    uint32_t got = lumilang_expr_debug_probes() - before;
    world();
    free(d);
    return (double) got / n;
}

/* @req UI-44: a point expression's compile is found by a binary search, not a walk of the table: 1000 coordinates compare
 * about log2(1000) compiles each, 64 about log2(64) (#1649). */
static void a_compile_lookup_grows_with_the_logarithm(void)
{
    double small = compile_probes(64), large = compile_probes(1000);
    start("each coordinate compares at most two binary searches of compiles: 20 for 1000, 12 for 64");
    if (large > 20.0 || small > 12.0) broke("%.1f compiles compared each for 1000, %.1f for 64", large, small);
    else passed();
}

/* @req UI-84: a patch parses the number a key holds once, however many coordinates read it. */
static void a_patched_number_is_parsed_once(void)
{
    lumilang_report_t report;
    char *d = many_points(200);
    world();
    render(d, "{\"k\":1.5}", &report);
    uint32_t before = lumilang_eval_debug_parses();
    render(d, "{\"k\":2.5}", &report);
    uint32_t n = lumilang_eval_debug_parses() - before;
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
    "\"hidden\":\"{lvl <= " ROW "}\"}"
static const char *DOC_NESTED = GRID_DOC("{\"type\":\"repeat\",\"count\":2,\"as\":\"row\",\"children\":["
    "{\"type\":\"repeat\",\"count\":4,\"children\":[" CELL("\"{(i + 0.5) * 100 / total}\"",
    "\"{(row + 0.5) * 100 / row_total}\"", "row") "]}]}");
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
    if (rect_draws() != 8 || strcmp(nested, written)) broke("nested %s, written out %s", nested, written);
    else passed();
    drawn_boxes(DOC_NESTED, "{\"lvl\":2}", "{\"lvl\":1}", nested, sizeof nested);
    drawn_boxes(DOC_WRITTEN, "{\"lvl\":2}", "{\"lvl\":1}", written, sizeof written);
    start("a patch hiding row 1 leaves the 4 boxes of row 0, as written out");
    if (rect_draws() != 4 || strcmp(nested, written)) broke("nested %s, written out %s", nested, written);
    else passed();
}

/* The same grid whose outer repeat names no `as`: both rows draw where row 0's formula puts them. */
#define SAME_ROW(X) CELL(X, "25", "0")
static const char *DOC_UNNAMED = GRID_DOC("{\"type\":\"repeat\",\"count\":2,\"children\":["
    "{\"type\":\"repeat\",\"count\":4,\"children\":[" SAME_ROW("\"{(i + 0.5) * 100 / total}\"") "]}]}");
static const char *DOC_UNNAMED_WRITTEN = GRID_DOC(
    SAME_ROW("12.5") "," SAME_ROW("37.5") "," SAME_ROW("62.5") "," SAME_ROW("87.5") ","
    SAME_ROW("12.5") "," SAME_ROW("37.5") "," SAME_ROW("62.5") "," SAME_ROW("87.5"));

/* @req UI-59: a nested repeat without `as`, which lumilangcheck refuses, draws every instance, not a run of none. */
static void a_nested_repeat_without_as_draws_its_instances(void)
{
    char nested[512], written[512];
    drawn_boxes(DOC_UNNAMED, "{\"lvl\":2}", NULL, nested, sizeof nested);
    drawn_boxes(DOC_UNNAMED_WRITTEN, "{\"lvl\":2}", NULL, written, sizeof written);
    start("a 2x4 nested repeat without `as` draws the 8 boxes written out draws");
    if (rect_draws() != 8 || strcmp(nested, written)) broke("nested %s, written out %s", nested, written);
    else passed();
}

/* Line k runs from (x0 + 20k, 10) to (x0 + 20k + 5, 50); in the repeat, its y is `10 + 40 * i`, `i` the point. The group
 * is the state's `side` square (100 px; 60 px resized), every state naming it. */
#define LINE_AS(X, Y0, Y1) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[\"{" X "}\"," Y0 "]," \
    "[\"{" X " + 5}\"," Y1 "]]}"
#define LINES_DOC(KIDS) \
    "{\"lumilang\":1,\"classes\":{\"l\":{\"stroke-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200," \
    "\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":\"{side}\",\"height\":\"{side}\"," \
    "\"children\":[" KIDS "]}]}}"
#define LINE_Y "\"{10 + 40 * i}\""
static const char *DOC_LINES_AS = LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":["
    LINE_AS("x0 + 20 * k", LINE_Y, LINE_Y) "]}");
static const char *DOC_LINES_WRITTEN = LINES_DOC(LINE_AS("x0", "10", "50") "," LINE_AS("x0 + 20", "10", "50") ","
    LINE_AS("x0 + 40", "10", "50") "," LINE_AS("x0 + 60", "10", "50"));

/* An FNV-1a hash of every pixel of `area` and, into `inked`, how many differ from the screen's ground (its last pixel). */
static uint32_t pixels_hashed(const lv_area_t *area, int *inked)
{
    uint16_t ground = rig_pixel(lv_display_get_horizontal_resolution(NULL) - 1, lv_display_get_vertical_resolution(NULL) - 1);
    uint32_t hash = 2166136261u;
    *inked = 0;
    for (int32_t y = area->y1; y <= area->y2; y++)
        for (int32_t x = area->x1; x <= area->x2; x++) {
            uint16_t pixel = rig_pixel(x, y);
            hash = (hash ^ pixel) * 16777619u;
            *inked += pixel != ground;
        }
    return hash;
}

/* #5346's documents: a component's run of boxes whose values read params `k` and `m`, each param a number or a value
 * naming the run's index `q` or the state; placed with them and with the defaults. A body reads the state as `/lv`: a
 * plain name in a component is the instance's own key. A param's `i` or `w` is the instance's, so no written-out form
 * draws it. */
static const char *const PARAMETER_VALUES[] = { "3", "{q*2}", "{q%3}", "{lv}", "{q%4+lv}", "{q+lv}", "{lv-q}" };
static const char *const PARAMETER_BODIES[][4] = {   /* at x, at y, the side, hidden */
    { "{q*6+4}", "{50+k*(q%3)}", "{m+q}", "{q==k}" },
    { "{(q*6+4)*100/w}", "{50+k*3+i}", "{m*2+k}", "" },
    { "{q*6+k}", "{h/10+m}", "{max(k,m)+/lv}", "{k>m+q}" },
};

/* `text` put at *at of `out` with the names `k` and `m` written out as `(first_value)` and `(second_value)`, a value's braces
 * dropped, and the global `/lv` as `lv`; NULL values leave it as it stands. */
static void parameters_written(char *out, size_t *at, size_t cap, const char *text, const char *first_value, const char *second_value)
{
    for (const char *from = text; *from && *at + 40 < cap; from++) {
        const char *value = *from == 'k' ? first_value : *from == 'm' ? second_value : NULL;
        if (first_value && *from == '/' && from[1] == 'l') continue;   /* a body reads the document's key as `/lv` */
        if (!value || (from > text && isalnum((unsigned char) from[-1])) || isalnum((unsigned char) from[1])) {
            out[(*at)++] = *from;
            continue;
        }
        int braced = value[0] == '{';
        *at += (size_t) snprintf(out + *at, cap - *at, "(%.*s)", (int) strlen(value) - 2 * braced, value + braced);
    }
    out[*at] = '\0';
}

/* `key` (after `lead`) and its value `text` written out into `out` at *at. */
static void parameter_put(char *out, size_t *at, size_t cap, const char *lead, const char *key, const char *text, const char *first_value,
                          const char *second_value)
{
    *at += (size_t) snprintf(out + *at, cap - *at, "%s\"%s\":\"", lead, key);
    parameters_written(out, at, cap, text, first_value, second_value);
    *at += (size_t) snprintf(out + *at, cap - *at, "\"");
}

/* A shapes group of body `body` run `count` times (nested: each a run of 3), its params written out where `first_value` is
 * given. */
static void parameter_group(char *out, size_t *at, size_t cap, int body, int count, bool nested, const char *first_value, const char *second_value)
{
    const char *const *values = PARAMETER_BODIES[body];
    *at += (size_t) snprintf(out + *at, cap - *at, "{\"type\":\"shapes\",\"width\":\"fill\",\"height\":120,\"children\":[{\"type\":"
                             "\"repeat\",\"count\":%d,\"as\":\"q\",\"children\":[%s{\"type\":\"box\",\"class\":\"{q%%2==0?'a':'b'}\"",
                             count, nested ? "{\"type\":\"repeat\",\"count\":3,\"children\":[" : "");
    parameter_put(out, at, cap, ",\"at\":{", "x", values[0], first_value, second_value);
    parameter_put(out, at, cap, ",", "y", values[1], first_value, second_value);
    parameter_put(out, at, cap, "},", "width", values[2], first_value, second_value);
    parameter_put(out, at, cap, ",", "height", values[2], first_value, second_value);
    if (*values[3]) parameter_put(out, at, cap, ",", "hidden", values[3], first_value, second_value);
    *at += (size_t) snprintf(out + *at, cap - *at, "}%s]}]}", nested ? "]}" : "");
}

#define PARAMETER_CLASSES "{\"lumilang\":1,\"classes\":{\"a\":{\"background-color\":\"#ff0000\"},\"b\":{\"background-color\":\"#00ff00\"}},"

/* A hash of the whole screen after `doc` loaded under the state where `lv` is 5, then where it is 9. */
static uint32_t parameter_pictures(const char *doc)
{
    lv_area_t screen = { 0, 0, lv_display_get_horizontal_resolution(NULL) - 1, lv_display_get_vertical_resolution(NULL) - 1 };
    lumilang_report_t report;
    int inked;
    rig_load(doc, "{\"lv\":5,\"q\":7}", &report);
    uint32_t first = pixels_hashed(&screen, &inked);
    rig_load(doc, "{\"lv\":9,\"q\":7}", &report);
    return first * 16777619u ^ pixels_hashed(&screen, &inked);
}

#define QUOTED(value) *(value) == '{' ? "\"" : "", value, *(value) == '{' ? "\"" : ""   /* a value string quoted, a number bare */

/* The document of params `first_value` and `second_value` into `doc` (an instance takes its component's params only with an id), and the same with them written out into `written`. */
static void parameter_documents(char *doc, char *written, size_t cap, int body, int count, bool nested, const char *first_value,
                                const char *second_value)
{
    size_t at = (size_t) snprintf(doc, cap, PARAMETER_CLASSES "\"components\":{\"dots\":{\"params\":{\"k\":3,\"m\":2},\"root\":");
    parameter_group(doc, &at, cap, body, count, nested, NULL, NULL);
    snprintf(doc + at, cap - at, "}},\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[{\"type\":"
             "\"dots\",\"id\":\"d1\",\"k\":%s%s%s,\"m\":%s%s%s},{\"type\":\"dots\",\"id\":\"d2\"}]}}", QUOTED(first_value), QUOTED(second_value));
    at = (size_t) snprintf(written, cap, PARAMETER_CLASSES "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[");
    parameter_group(written, &at, cap, body, count, nested, first_value, second_value);
    at += (size_t) snprintf(written + at, cap - at, ",");
    parameter_group(written, &at, cap, body, count, nested, "3", "2");
    snprintf(written + at, cap - at, "]}}");
}

/* @req UI-59 - a run whose values read a component's params draws as the run with its params written into its values,
 * a param naming the run's index too: 588 documents, runs shorter and longer than the length that is traced (#5346). */
static void parameters_draw_as_written_out(void)
{
    static char doc[4096], written[4096];
    enum { VALUES = sizeof PARAMETER_VALUES / sizeof *PARAMETER_VALUES };
    int documents = 0, differ = 0;
    char first[160] = "";
    for (int combination = 0; combination < VALUES * VALUES * 12; combination++) {
        const char *first_value = PARAMETER_VALUES[combination / (VALUES * 12)], *second_value = PARAMETER_VALUES[combination / 12 % VALUES];
        int body = combination % 3, count = combination / 3 % 2 ? 12 : 6;
        bool nested = combination / 6 % 2;
        parameter_documents(doc, written, sizeof doc, body, count, nested, first_value, second_value);
        documents++;
        if (parameter_pictures(doc) == parameter_pictures(written)) continue;
        if (!differ++) snprintf(first, sizeof first, "k %s, m %s, body %d, %d instances%s", first_value, second_value, body, count, nested ? ", nested" : "");
    }
    start("588 runs reading params draw as their params written out");
    if (documents != 588 || differ) broke("%d of %d documents differ, the first: %s", differ, documents, first);
    else passed();
}

/* A whole frame's pixels over the group into `out` as "hash/inked;": a records build strokes a line itself, with no draw
 * call to count. Inked pixels, -1 no group. */
static int stroked_segments(char *out, size_t cap)
{
    *out = '\0';
    if (frame_over("meter") < 0) return -1;
    int inked;
    uint32_t hash = pixels_hashed(&s_group, &inked);
    snprintf(out, cap, "%08x/%d;", (unsigned) hash, inked);
    return inked;
}

/* `doc` built at x0 10 into `fresh`, then patched to x0 12 into `patched`; how many it strokes, or -1 if the patch rebuilt. */
static int lines_fresh_then_patched(const char *doc, char *fresh, char *patched, size_t cap)
{
    lumilang_report_t report;
    world();
    render(doc, "{\"x0\":10,\"side\":100}", &report);
    int drawn = stroked_segments(fresh, cap);
    render_t patch = render(doc, "{\"x0\":12,\"side\":100}", &report);
    return stroked_segments(patched, cap) == drawn && !rebuilt(&patch) ? drawn : -1;
}

/* @req UI-59 @req UI-43: a flat repeat's `as` reads the instance in `points`, `i` the point (#3299). */
static void points_read_a_flat_repeats_as(void)
{
    char as[512], as_patched[512], written[512], written_patched[512];
    int drawn = lines_fresh_then_patched(DOC_LINES_AS, as, as_patched, sizeof as);
    lines_fresh_then_patched(DOC_LINES_WRITTEN, written, written_patched, sizeof written);
    start("4 lines whose points read the repeat's `as` draw the pixels of the 4 lines written out");
    if (drawn <= 0 || strcmp(as, written)) broke("%d drawn: %s, written out %s", drawn, as, written);
    else passed();
    start("a patch moving `x0`, not a rebuild, moves them as it moves the lines written out");
    if (drawn <= 0 || strcmp(as_patched, written_patched)) broke("%d drawn: %s, written out %s", drawn, as_patched, written_patched);
    else passed();
}

#define KEPT_LINES(COUNT, X) LINES_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[" \
    LINE_AS(X, LINE_Y, LINE_Y) "]}")

/* `doc`'s strokes into `out` under `state`, then under `resized` (the group at 60 px) into `then`; how many at first. */
static int strokes_then_resized(const char *doc, const char *state, const char *resized, char *out, char *then, size_t cap)
{
    lumilang_report_t report;
    world();
    render(doc, state, &report);
    int drawn = stroked_segments(out, cap);
    render(doc, resized, &report);
    stroked_segments(then, cap);
    return drawn;
}

/* Heap bytes `doc` holds once built and drawn, beyond the empty world. */
static long built_bytes(const char *doc)
{
    lumilang_report_t report;
    cmp_heap_t heap;
    world();
    cmp_heap_read(&heap);
    long before = (long) heap.live;
    render(doc, "{\"side\":100}", &report);
    cmp_heap_read(&heap);
    long held = (long) heap.live - before;
    world();
    return held;
}

/* @req UI-59 @req UI-43: points reading only the repeat's `as` draw the lines written out, after a resize too, and an
 * instance holds little (#3303); a point off the hundredths grid draws the same. */
static void points_of_the_index_alone_are_records(void)
{
    char kept[512], kept_resized[512], written[512], written_resized[512];
    int drawn = strokes_then_resized(KEPT_LINES("4", "10 + 20 * k"), "{\"side\":100}", "{\"side\":60}", kept, kept_resized, sizeof kept);
    strokes_then_resized(DOC_LINES_WRITTEN, "{\"x0\":10,\"side\":100}", "{\"x0\":10,\"side\":60}", written, written_resized, sizeof written);
    start("4 lines whose points read only `as` draw the lines written out, and again resized");
    if (drawn <= 0 || strcmp(kept, written) || strcmp(kept_resized, written_resized))
        broke("%d drawn: %s | %s, written out %s | %s", drawn, kept, kept_resized, written, written_resized);
    else passed();
    long per_instance = (built_bytes(KEPT_LINES("12", "10 + 20 * k")) - built_bytes(KEPT_LINES("4", "10 + 20 * k"))) / 8;
    start("such a line holds under 64 B of heap an instance on the host");
    if (per_instance >= 64) broke("%ld B an instance", per_instance);
    else passed();
    char off[512], off_resized[512];
    drawn = strokes_then_resized(KEPT_LINES("4", "10.004 + 20 * k"), "{\"side\":100}", "{\"side\":60}", off, off_resized, sizeof off);
    start("off the hundredths grid, the lines still draw");
    if (drawn <= 0) broke("%d pixel(s) inked", drawn);
    else passed();
}

/* Line k from (X0 + 8k, Y) to (X1 + 8k, Y), Y = `20 + 30 * i + z`: its x reads only `as`, its y a key. */
#define MIXED_Y "\"{20 + 30 * i + z}\""
#define MIXED_LINES(COUNT) LINES_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[{\"type\":\"line\"," \
    "\"class\":\"l\",\"points\":[[\"{10 + 8 * k}\"," MIXED_Y "],[\"{15 + 8 * k}\"," MIXED_Y "]]}]}")
#define MIXED_AT(X0, X1) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[" X0 "," MIXED_Y "],[" X1 "," MIXED_Y "]]}"
#define MIXED_WRITTEN LINES_DOC(MIXED_AT("10", "15") "," MIXED_AT("18", "23") "," MIXED_AT("26", "31") "," MIXED_AT("34", "39"))

/* `doc` built at z 0 into `fresh`, then patched to z 7 into `patched`; the point expressions the patch ran, -1 if it rebuilt. */
static long mixed_fresh_then_patched(const char *doc, char *fresh, char *patched, size_t cap)
{
    lumilang_report_t report;
    uint32_t reads, before, after;
    world();
    render(doc, "{\"z\":0,\"side\":100}", &report);
    stroked_segments(fresh, cap);
    lumilang_eval_debug_counts(&reads, &before);
    render_t patch = render(doc, "{\"z\":7,\"side\":100}", &report);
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
    if (!waiting("a patch runs the 8 expressions that read a key, as the lines written out do, not the 8 that read `as`")) {
        start("and a patch runs the 8 expressions that read a key, as the lines written out do, not the 8 that read `as`");
        if (evaluated != written_evaluated || evaluated != 8) broke("%ld run, written out %ld", evaluated, written_evaluated);
        else passed();
    }
    long per_instance = (built_bytes(MIXED_LINES("12")) - built_bytes(MIXED_LINES("4"))) / 8;
    start("and each holds under 300 B of heap on the host");
    if (per_instance >= 300) broke("%ld B an instance", per_instance);
    else passed();
}

/* A group whose side the state's `side` sets (100 px; 60 px resized) holding `KIDS`, boxes of class c. */
#define DOTS_DOC(KIDS) \
    "{\"lumilang\":1,\"classes\":{\"c\":{\"background-color\":\"ok\"}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200," \
    "\"children\":[{\"type\":\"shapes\",\"id\":\"meter\",\"width\":\"{side}\",\"height\":\"{side}\",\"children\":[" KIDS "]}]}}"
#define DOT(X, HIDE) "{\"type\":\"box\",\"class\":\"c\",\"width\":\"8%\",\"height\":\"8%\",\"at\":{\"x\":\"{" X "}\",\"y\":40}" HIDE "}"
#define DOTS(COUNT, X, HIDE) DOTS_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"children\":[" DOT(X, HIDE) "]}")
#define HIDE_ODD ",\"hidden\":\"{i % 2 == 1}\""
#define HIDE_AT(INDEX) ",\"hidden\":\"{" INDEX " % 2 == 1}\""
#define EVEN(N) "10 + 5 * " N
#define UNEVEN(N) "50 + 40 * cos(" N " * 50)"

/* The boxes `doc`'s group draws at 100 px into `out`, and resized to 60 px by a patch into `resized`. */
static void boxes_then_resized(const char *doc, char *out, char *resized, size_t cap)
{
    lumilang_report_t report;
    drawn_boxes(doc, "{\"side\":100}", NULL, out, cap);
    *resized = '\0';
    if (!*out) return;
    render(doc, "{\"side\":60}", &report);
    frame_over("meter");
    areas_listed(resized, cap, rect_draws(), rect_draw);
}

/* @req UI-59: a repeat of one box reading only its index draws what its instances written out draw, fresh and resized,
 * placed in even steps or not and some hidden; an instance placed in even steps holds no heap, one placed otherwise only
 * its place (4 B). */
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
    for (int copy = 0; copy < n && at < cap; copy++) at += (size_t) snprintf(out + at, cap - at, "%s%s", copy ? "," : "", one);
    return out;
}

/* How many boxes a whole frame draws over a group whose children are `kids`, and the report's ignored count; -1 no group. */
static int boxes_drawn(const char *kids, int *ignored)
{
    static char doc[16384];
    lumilang_report_t report;
    snprintf(doc, sizeof doc, GRID_DOC("%s"), kids);
    world();
    render(doc, "{\"lvl\":9}", &report);
    *ignored = report.ignored_props;
    return frame_over("meter");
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


/* `doc`'s strokes drawn band by band: ten 20-row strips of its 200 px root, each a frame of its own over a marked strip,
 * each strip's pixels as "|hash/inked" ("!" when the frame drew nothing); its literal points packed. */
static void strokes_in_bands(const char *doc, char *out, size_t cap)
{
    luminode_pack_points = true;
    bool shown = meter_laid_out(doc, "{\"side\":100}");
    luminode_pack_points = false;
    *out = '\0';
    for (int band = 0, at = 0; shown && band < 10 && (size_t) at < cap; band++) {
        lv_area_t strip = { 0, band * 20, 199, band * 20 + 19 };
        s_rects = 0;
        lv_inv_area(NULL, &strip);
        rig_run(rig_now() + 5);
        int inked;
        uint32_t hash = pixels_hashed(&strip, &inked);
        at += snprintf(out + at, cap - (size_t) at, "|%08x/%d%s", (unsigned) hash, inked, s_rects ? "" : "!");
    }
}

/* @req UI-59: a kept record a band misses is not drawn there, one whose stroke reaches into it is: 4 lines 3 px from a
 * band's edge draw in each band what their written-out lines draw. */
static void kept_points_draw_in_the_bands_they_reach(void)
{
    static char kept[512], written[512];
    strokes_in_bands(LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\","
                               "\"points\":[[10, \"{17 + 23 * k}\"], [90, \"{17 + 23 * k}\"]]}]}"), kept, sizeof kept);
    strokes_in_bands(LINES_DOC("{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,17],[90,17]]},"
                               "{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,40],[90,40]]},"
                               "{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,63],[90,63]]},"
                               "{\"type\":\"line\",\"class\":\"l\",\"points\":[[10,86],[90,86]]}"), written, sizeof written);
    start("4 kept lines near band edges draw in each of ten bands what the written-out lines draw");
    if (!*kept || strchr(kept, '!') || strcmp(kept, written)) broke("kept %s, written out %s", kept, written);
    else passed();
}

/* Four lines whose points step by a third of a hundredth, off the hundredths grid: `Z` is "" or " + z" (a key, so each
 * point is computed at every patch); and the same twelve. */
#define OFF_GRID_LINE(COUNT, Z) LINES_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[{\"type\":\"line\"," \
    "\"class\":\"l\",\"points\":[[\"{10.0033 + 20.3333 * k" Z "}\",\"{10.7071 + 40.3333 * i" Z "}\"]," \
    "[\"{15.1234 + 20.3333 * k" Z "}\",\"{11.1111 + 40.3333 * i" Z "}\"]]}]}")

/* @req UI-59: a line whose computed points are off the hundredths grid is a record too, its points kept as floats (8 B a
 * point): it draws what the same line reading a key draws, fresh, resized and in each of ten bands, and holds under 80 B. */
static void off_grid_points_are_kept_as_floats(void)
{
    char kept[512], kept_resized[512], read[512], read_resized[512];
    int drawn = strokes_then_resized(OFF_GRID_LINE("4", ""), "{\"side\":100}", "{\"side\":60}", kept, kept_resized, sizeof kept);
    strokes_then_resized(OFF_GRID_LINE("4", " + z"), "{\"z\":0,\"side\":100}", "{\"z\":0,\"side\":60}", read, read_resized, sizeof read);
    start("4 lines off the hundredths grid draw what the same lines reading a key draw, and again resized");
    if (drawn <= 0 || strcmp(kept, read) || strcmp(kept_resized, read_resized))
        broke("%d inked: %s | %s, reading a key %s | %s", drawn, kept, kept_resized, read, read_resized);
    else passed();
    static char banded[512], banded_read[512];
    strokes_in_bands(LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\","
                               "\"points\":[[10.0033, \"{17.0071 + 23.0011 * k}\"], [90.0021, \"{17.0071 + 23.0011 * k}\"]]}]}"),
                     banded, sizeof banded);
    strokes_in_bands(LINES_DOC("{\"type\":\"repeat\",\"count\":4,\"as\":\"k\",\"children\":[{\"type\":\"line\",\"class\":\"l\","
                               "\"points\":[[10.0033, \"{17.0071 + 23.0011 * k + z}\"], [90.0021, \"{17.0071 + 23.0011 * k + z}\"]]}]}"),
                     banded_read, sizeof banded_read);
    start("4 such lines near band edges draw in each of ten bands what the same lines reading a key draw");
    if (!*banded || strchr(banded, '!') || strcmp(banded, banded_read)) broke("kept %s, reading a key %s", banded, banded_read);
    else passed();
    long per_instance = (built_bytes(OFF_GRID_LINE("12", "")) - built_bytes(OFF_GRID_LINE("4", ""))) / 8;
    start("and each holds under 80 B of heap on the host");
    if (per_instance >= 80) broke("%ld B an instance", per_instance);
    else passed();
}

/* @req UI-59: the caps count nested instances as lumilangcheck does (test_nested_repeat.mjs): 1024 shapes and 255 repeat
 * entries draw, one more of either draws nothing; a third level is not drawn (F112). */
static void nested_caps_count_as_lumilangcheck(void)
{
    static char four[256], kids[4096];
    int ignored;
    copies(four, sizeof four, BOX, 4);
    snprintf(kids, sizeof kids, "{\"type\":\"repeat\",\"count\":16,\"as\":\"row\",\"children\":[{\"type\":\"repeat\",\"count\":16,"
             "\"children\":[%s]}]}", four);
    start("16 rows of 16 instances of 4 boxes: 1024 drawn");
    int drawn = boxes_drawn(kids, &ignored);
    if (drawn != 1024 || ignored) broke("%d drawn, %d ignored", drawn, ignored);
    else passed();
    strcat(kids, "," BOX);
    start("one box more, 1025: none drawn");
    drawn = boxes_drawn(kids, &ignored);
    if (drawn != 0 || !ignored) broke("%d drawn, %d ignored", drawn, ignored);
    else passed();
    for (int parts = 15; parts <= 16; parts++) {
        int at = snprintf(kids, sizeof kids, "{\"type\":\"repeat\",\"count\":16,\"as\":\"row\",\"children\":[");
        at += (int) strlen(copies(kids + at, sizeof kids - (size_t) at, "{\"type\":\"repeat\",\"count\":1,\"children\":[" BOX "]}", parts));
        snprintf(kids + at, sizeof kids - (size_t) at, "]}");
        start(parts == 15 ? "16 rows of 15 inner repeats, 240 entries: 240 drawn" : "16 rows of 16, 256 entries: none drawn (F113)");
        drawn = boxes_drawn(kids, &ignored);
        if (parts == 15 ? drawn != 240 || ignored : drawn != 0 || !ignored) broke("%d drawn, %d ignored", drawn, ignored);
        else passed();
    }
    start("a repeat three deep is not drawn, its siblings are (F112)");
    drawn = boxes_drawn("{\"type\":\"repeat\",\"count\":2,\"as\":\"row\",\"children\":[{\"type\":\"repeat\",\"count\":2,\"children\":["
                        BOX ",{\"type\":\"repeat\",\"count\":2,\"children\":[" BOX "]}]}]}", &ignored);
    if (drawn != 4 || !ignored) broke("%d drawn, %d ignored", drawn, ignored);
    else passed();
}

/* `doc` under `state`, then patched to each of `thens` in turn: after each patch, the areas it marked and the rects its
 * frame drew, then what a whole frame strokes and fills over the group, "|" between them. */
static void patch_trail(const char *doc, const char *state, const char *const *thens, int patches, char *out, size_t cap)
{
    lumilang_report_t report;
    bool shown = meter_laid_out(doc, state);
    *out = '\0';
    for (int patch = 0; shown && patch < patches; patch++) {
        char invalid[256], drawn[512], rects[512];
        inv_reset();
        render(doc, thens[patch], &report);
        int patched = rect_draws();
        areas_listed(invalid, sizeof invalid, inv_areas(), inv_area);
        stroked_segments(drawn, sizeof drawn);
        areas_listed(rects, sizeof rects, rect_draws(), rect_draw);
        size_t at = strlen(out);
        snprintf(out + at, cap - at, "%s %s/%d rect|%s|", drawn, invalid, patched, rects);
    }
}

/* Bar K of a repeat as `k` or written out: its top reads `top`, its class `hot`, its turn `turn`, its hiding `n`. */
#define READ_BAR(K) "{\"type\":\"polygon\",\"class\":[\"p\",\"{hot == " K " ? 'q' : ''}\"],\"hidden\":\"{" K \
    " >= n}\",\"rotate\":\"{turn + " K "}\",\"points\":[[\"{10 + 20 * " K "}\",80],[\"{16 + 20 * " K \
    "}\",80],[\"{16 + 20 * " K "}\",\"{top - " K " * 7}\"],[\"{10 + 20 * " K "}\",\"{top - " K " * 7}\"]]}"
/* A group of side SIDE (100, or the state's `side`) whose class q strokes WIDTH px. */
#define READS_DOC_STROKE(KIDS, WIDTH, SIDE) \
    "{\"lumilang\":1,\"classes\":{\"p\":{\"fill-color\":\"ok\",\"stroke-color\":\"ok\"},\"q\":{\"fill-color\":\"danger\"," \
    "\"stroke-color\":\"warn\",\"stroke-width\":" WIDTH "}},\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":[" \
    "{\"type\":\"shapes\",\"id\":\"meter\",\"width\":" SIDE ",\"height\":" SIDE ",\"children\":[" KIDS "]}]}}"
#define READS_DOC(KIDS) READS_DOC_STROKE(KIDS, "3", "100")
#define READ_BARS(COUNT) READS_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[" READ_BAR("k") "]}")
#define READ_BARS_STROKE(COUNT, WIDTH) \
    READS_DOC_STROKE("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"children\":[" READ_BAR("k") "]}", WIDTH, "100")
#define EASED_BARS(COUNT) \
    READS_DOC("{\"type\":\"repeat\",\"count\":" COUNT ",\"as\":\"k\",\"binding\":{\"r\":{\"$\":\"top\",\"ease\":\"follow\"}}," \
              "\"children\":[{\"type\":\"polygon\",\"class\":\"p\",\"points\":[[\"{10 + 20 * k}\", 80],[\"{16 + 20 * k}\", 80]," \
              "[\"{16 + 20 * k}\", \"{r - k * 7}\"]]}]}")
#define READ_BARS_WRITTEN READS_DOC(READ_BAR("0") "," READ_BAR("1") "," READ_BAR("2") "," READ_BAR("3"))
/* Spoke K reads the box (`vw`, `vh`) in its points and its index in its turn, as instrument_radar's rings. */
#define BOX_SPOKE(K) "{\"type\":\"line\",\"class\":\"p\",\"rotate\":\"{" K " * 30}\",\"points\":[{\"x\":\"{50 + 40 * min(vh, vw)}\"," \
    "\"y\":50},{\"x\": \"{50 - 40 * min(vh, vw)}\", \"y\": 50}]}"
#define SPOKES(KIDS) READS_DOC_STROKE(KIDS, "3", "\"{side}\"")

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
 * moves, a flipped class, hiding, showing and a turn it draws and marks as its polygons written out, evaluating and
 * resolving no more than they do; one reading the box draws its lines written out, resized too; each holds little. */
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
    start("4 bars reading keys in points, turn, class and hiding draw and mark as written out over 6 patches");
    if (!*repeated || strcmp(repeated, written)) broke("%.600s\n    written out %.600s", repeated, written);
    else passed();
    uint32_t evaluated = 0, resolved = 0, written_evaluated = 0, written_resolved = 0;
    trail_costs(READ_BARS("4"), thens, PATCHES, &evaluated, &resolved);
    trail_costs(READ_BARS_WRITTEN, thens, PATCHES, &written_evaluated, &written_resolved);
    if (!waiting("a patch moving only their tops runs their point expressions and resolves no class, as written out")) {
        start("and a patch moving only their tops runs their point expressions and resolves no class, as written out");
        if (evaluated != written_evaluated || resolved != written_resolved || !evaluated || resolved)
            broke("%u run, %u resolved, written out %u, %u", (unsigned) evaluated, (unsigned) resolved,
                  (unsigned) written_evaluated, (unsigned) written_resolved);
        else passed();
    }
    char spokes[512], spokes_resized[512], spokes_written[512], spokes_written_resized[512];
    int drawn = strokes_then_resized(SPOKES("{\"type\":\"repeat\",\"count\":3,\"children\":[" BOX_SPOKE("i") "]}"), "{\"side\":100}",
                                     "{\"side\":60}", spokes, spokes_resized, sizeof spokes);
    strokes_then_resized(SPOKES(BOX_SPOKE("0") "," BOX_SPOKE("1") "," BOX_SPOKE("2")), "{\"side\":100}", "{\"side\":60}",
                         spokes_written, spokes_written_resized, sizeof spokes_written);
    start("3 spokes whose points read the box draw the spokes written out, and again resized");
    if (drawn <= 0 || strcmp(spokes, spokes_written) || strcmp(spokes_resized, spokes_written_resized))
        broke("%d inked: %s | %s, written out %s | %s", drawn, spokes, spokes_resized, spokes_written, spokes_written_resized);
    else passed();
    long per_instance = (built_bytes(READ_BARS("12")) - built_bytes(READ_BARS("4"))) / 8;
    start("and such a bar holds under 128 B of heap an instance on the host");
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
    "\"hidden\":\"{" HIDDEN "}\"}"
#define STEPPED(N) "\"{10 + step * " N "}\""
#define SPOKE(ROTATE) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[50,10],[50,40]],\"rotate\":\"{" ROTATE "}\"}"
#define SPOKE_HIDING(ROTATE, HIDDEN) "{\"type\":\"line\",\"class\":\"l\",\"points\":[[50,10],[50,40]],\"rotate\":\"{" ROTATE \
    "}\",\"hidden\":\"{" HIDDEN "}\"}"
#define TURNED_BAR(ROTATE) "{\"type\":\"box\",\"width\":8,\"height\":8,\"class\":\"c\",\"at\":{\"x\":30,\"y\":30},\"rotate\":\"{" ROTATE "}\"}"
#define PETAL(ROTATE, HIDDEN) "{\"type\":\"polygon\",\"class\":\"c\",\"points\":[[30,20],[38,20],[38,34],[30,34],[28,27]],\"rotate\":\"{" ROTATE \
    "}\",\"hidden\":\"{" HIDDEN "}\"}"
#define LIT(COND, X) "{\"type\":\"box\",\"width\":8,\"height\":8,\"class\":[\"c\",\"{" COND " ? 'd' : ''}\"],\"at\":{\"x\":" X ",\"y\":30}}"
#define WIDE(W) "{\"type\":\"box\",\"class\":\"c\",\"height\":8,\"at\":{\"x\":30,\"y\":30},\"width\":\"{" W "}\"}"
#define TAG(Y) "{\"type\":\"label\",\"class\":\"c\",\"text\":\"{i < lvl ? 'on' : 'off'}\",\"at\":{\"x\":30,\"y\":\"{" Y "}\"}}"

/* @req UI-59: a repeat whose `at`, `hidden` or `rotate` reads state or a bound value is one template, re-read when the
 * value moves: it draws what its instances written out draw and marks the areas they mark. */
static void a_repeat_that_reads_is_a_template(void)
{
    static const struct { const char *name, *run, *written, *state, *then[4]; } cases[] = {
        { "hidden by a bound value",
          BAR_DOC("{\"type\":\"repeat\",\"count\":6,\"children\":[" BAR("\"{10 + 15 * i}\"", "lvl <= i") "]}"),
          BAR_DOC(BAR("10", "lvl <= 0") "," BAR("25", "lvl <= 1") "," BAR("40", "lvl <= 2") "," BAR("55", "lvl <= 3") ","
                  BAR("70", "lvl <= 4") "," BAR("85", "lvl <= 5")),
          "{\"lvl\":4}", { "{\"lvl\":1}", "{\"lvl\":6}", "{\"lvl\":6}", "{\"lvl\":0}" } },
        { "placed by a key",
          BAR_DOC("{\"type\":\"repeat\",\"count\":5,\"children\":[" BAR("\"{10 + step * i * i}\"", "0") "]}"),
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
          BAR_DOC("{\"type\":\"repeat\",\"count\":6,\"children\":[" LIT("i < lvl", "\"{10 + 15 * i}\"") "]}"),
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
        snprintf(name, sizeof name, "a repeat %s, patched %d times, draws and marks as its instances written out", cases[index].name, patches);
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
    long hidden = (built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":16,\"children\":[" BAR("\"{10 + 5 * i}\"", "lvl <= i") "]}"))
                 - built_bytes(BAR_DOC("{\"type\":\"repeat\",\"count\":4,\"children\":[" BAR("\"{10 + 5 * i}\"", "lvl <= i") "]}"))) / 12;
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

/* UI-92 on the glass's one list (surface_keep()): twenty bars that each grow in one update keep 24 areas on the bars,
 * not the glass, and an area apart is added; 33 boxes apart in one corner join into their bounds, not the glass. */
static void the_glass_list_drops_held_areas_and_joins_full(void)
{
    if (!meter_laid_out(DOC_LEVEL, "{\"lvl\":5}")) return;
    rig_run(rig_now() + 5);
    lv_display_t *d = lv_display_get_default();
    start("twenty bars that grow keep 24 areas on the bars, not the glass");
    uint16_t before = d->inv_p;
    for (int32_t i = 0; i < 20; i++) {
        lumilang_dirty_debug(&(lv_area_t) { 2, i * 4, 4, i * 4 + 1 });
        lumilang_dirty_debug(&(lv_area_t) { 2, i * 4, 8 + i, i * 4 + 1 });
    }
    lv_area_t bars = { 2, 0, 27, 77 };
    bool on = true;
    for (uint16_t i = 0; i < d->inv_p; i++) on &= lv_area_is_in(&d->inv_areas[i], &bars, 0);
    if (before || d->inv_p != 24 || !on) broke("%u area(s) before, %u after, all on the bars: %d", before, d->inv_p, on);
    else passed();
    start("an area holding none of them is added");
    lumilang_dirty_debug(&(lv_area_t) { 100, 100, 101, 101 });
    if (d->inv_p != 25) broke("%u area(s), want 25", d->inv_p);
    else passed();
    rig_run(rig_now() + 5);
    start("a 33rd area apart joins all into their bounds, not the glass");
    for (int32_t i = 0; i < 33; i++)
        lumilang_dirty_debug(&(lv_area_t) { (i % 11) * 6, (i / 11) * 6, (i % 11) * 6 + 2, (i / 11) * 6 + 2 });
    lv_area_t box = { 0, 0, 10 * 6 + 2, 2 * 6 + 2 };
    if (d->inv_p != 1 || !lv_area_is_equal(&d->inv_areas[0], &box))
        broke("%u area(s), the first %d,%d..%d,%d", d->inv_p, (int) d->inv_areas[0].x1, (int) d->inv_areas[0].y1, (int) d->inv_areas[0].x2, (int) d->inv_areas[0].y2);
    else passed();
    rig_run(rig_now() + 5);
}

/* A 3D scene whose camera angle, a face's corner and a box's class read state, a level past -3..3 among its ramps'. */
#define SCENE_DOC(SHADOW) \
    "{\"lumilang\":1,\"classes\":{\"wall0\":{\"fill-color\":\"#404040\"},\"wall1\":{\"fill-color\":\"#c0c0c0\"}," \
    "\"sign\":{\"background-color\":\"#ffffff\"" SHADOW "}},\"root\":{\"type\":\"shapes\",\"width\":200,\"height\":200," \
    "\"camera\":{\"angle\":\"{yaw}\",\"scale\":[8,8],\"levels\":[-9]},\"children\":[" \
    "{\"type\":\"cuboid\",\"class\":\"wall\",\"position\":[0,0,0],\"size\":[4,4,4]}," \
    "{\"type\":\"face\",\"class\":\"wall\",\"points\":[[0,0,0],[2,0,0],[2,2,\"{rise}\"]]}," \
    "{\"type\":\"box\",\"class\":\"{rise > 0 ? 'sign' : 'wall0'}\",\"position\":[0,0,6],\"width\":20,\"height\":10}]}}"

/* The keys a scene's reads kept and its box's shadow go with it, and its level past the range is counted. @req UI-104 @req SEC-22 */
static void a_replaced_scene_gives_back_its_group(void)
{
    lumilang_report_t report;
    cmp_heap_t heap;
    long held[2];
    unsigned counted = lumilang_guard().camera_held;
    for (int shadowed = 0; shadowed < 2; shadowed++) {
        world();
        render(shadowed ? SCENE_DOC(",\"shadow-blur\":4,\"shadow-color\":\"#000000\"") : SCENE_DOC(""), "{\"yaw\":30,\"rise\":1}", &report);
        render("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &report);
        world();
        cmp_heap_read(&heap);
        held[shadowed] = (long) heap.live;
    }
    start("a replaced scene, one with a shadowed box too, holds no byte of its group");
    if (held[1] != held[0]) broke("%ld B more after the second scene", held[1] - held[0]);
    else passed();
    start("a ramp level past -3..3 is held there and counted");
    if (lumilang_guard().camera_held - counted != 2) broke("%u counted for two scenes", lumilang_guard().camera_held - counted);
    else passed();
}

int main(void)
{
    printf("UI-59 - a `shapes` group, one record, repainted per child\n\n");
    rig_direct(true);
    a_group_is_one_record_that_draws_its_cells();
    a_relit_run_invalidates_only_its_cells();
    the_glass_list_drops_held_areas_and_joins_full();
    a_scatter_stays_within_the_area_budget();
    an_unrelated_key_invalidates_nothing();
    a_widget_condition_reads_its_instance();
    a_swapped_class_resizes_its_shape();
    a_record_that_reads_invalidates_old_and_new();
    a_box_record_follows_a_theme_change();
    a_theme_that_moves_no_colour_redraws_nothing();
    repeat_records_read_their_instance();
    a_binding_reads_the_group_size();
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
    a_computed_class_name_is_found_without_a_walk();
    a_class_named_like_a_word_applies();
    a_compile_lookup_grows_with_the_logarithm();
    a_patched_number_is_parsed_once();
    a_shared_turn_is_computed_once();
    turned_records_project_once();
    a_nested_repeat_draws_its_grid();
    a_nested_repeat_without_as_draws_its_instances();
    parameters_draw_as_written_out();
    points_read_a_flat_repeats_as();
    points_of_the_index_alone_are_records();
    a_line_keeps_only_the_points_that_read();
    templates_count_their_instances();
    a_repeat_of_one_box_is_a_template();
    nested_caps_count_as_lumilangcheck();
    kept_points_draw_in_the_bands_they_reach();
    off_grid_points_are_kept_as_floats();
    a_repeat_whose_points_read_is_a_record();
    a_repeat_that_reads_is_a_template();
    a_repeat_instance_holds_little();
    a_replaced_scene_gives_back_its_group();
    printf("\nUI-59: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
