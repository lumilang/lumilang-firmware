/*
 * The chip app's raw arm (chip/, tools/flashcompare.py; the host suite's LVGL arm is arm_lvgl.c): the same three screens, written by hand against LVGL's C API, as the panel would carry them compiled
 * in. It links no renderer, parser or theme, and no lv_label (no image does): a text is a plain object drawn through
 * lv_draw_label. Its colours and pixel sizes are the numbers the lumilang arm resolves at run time (arm_lumilang.c's
 * @@TOKEN dump; millimetres at 150 dpi with lumilang.c's round-up), so the framebuffers match byte for byte.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "cmp_arm.h"
#include "lumilang_fonts.h"          /* the generated faces only; not the theme */

/* --------------------------------------------------------- the palette */
/* Filled from arm_lumilang.c's @@TOKEN dump; see raw_palette.h. */
#include "raw_palette.h"
#include "scale_screens.h"

#define C(hex) lv_color_hex(hex)

/* Millimetres, converted once at 150 dpi with the round-up rule in
 * lumilang.c's mm_to_px(): px = ceil(mm * dpi / 25.4) past a 0.05 px slack. */
#define PX_0_6MM   4
#define PX_0_5MM   3
#define PX_0_9MM   6
#define PX_1MM     6
#define PX_1_5MM   9
#define PX_9MM    54
#define PX_14MM   83

static cmp_screen_t s_screen;
static int s_n;
static int s_nodes;

/* What the arm keeps so a state change can be one call instead of a rebuild:
 * the two labels the value screen updates, the grid's readout, and - for the
 * list - a recycler's worth of row widgets. This is the raw arm's own
 * bookkeeping and it is charged to it.
 *
 * The list holds **visible rows plus three**, not one widget per row. That is
 * what a competent hand-written long list does (it is what RecyclerView does),
 * and it is the arm lumilang deserves to be judged against: a naive
 * one-widget-per-row list is not a fair opponent, it just runs out of pool.
 * A slot renders whatever index it currently shows, so there is no per-row
 * text array either - the text is regenerated from the index when a slot is
 * rebound.
 *
 * 24 slots is the compile-time ceiling: a 7 mm row on the tallest panel in
 * plugin/targets.json spans fewer than twenty rows, and three of prefetch on
 * top of that is the whole window. It is a bound, not an allocation policy -
 * only `s_win` of them are ever created. */
#define RAW_WINDOW_MAX 24
static lv_obj_t *s_time_lbl, *s_note_lbl, *s_read_lbl, *s_list;
static lv_obj_t *s_slot[RAW_WINDOW_MAX], *s_slot_lbl[RAW_WINDOW_MAX];
static char s_slot_txt[RAW_WINDOW_MAX][16];
static int s_win, s_first = -1, s_rows;
static char s_time_txt[16], s_read_txt[16];

/* One row is 9 mm plus a 1 mm gap. Both arms lay the list out on this pitch;
 * lumilang derives it by measuring a template copy, a hand-written screen knows
 * it because it wrote the row. */
#define ROW_PITCH (PX_9MM + PX_1MM)

const char *arm_name(void) { return "raw"; }

void arm_init(void)
{
    /* Nothing to resolve. The faces are the generated tables straight out of
     * lumilang/engine/theme/; only the ones these screens name are linked, which
     * is the difference between a screen that knows its own fonts and a
     * renderer that must be able to answer any role a document asks for. */
}

/* ------------------------------------------------- the shared scaffolding */

/* lumilang.c's style_ground(): what a screen looks like before anything is on
 * it. A hand-written panel writes this once too. */
void ground(lv_obj_t *object)
{
    lv_obj_set_style_bg_color(object, C(TOK_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_text_color(object, C(TOK_FG), LV_PART_MAIN);
    lv_obj_set_style_text_font(object, &hearth_body_17, LV_PART_MAIN);
    lv_obj_set_style_border_width(object, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(object, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(object, 0, LV_PART_MAIN);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}

/* A layout container: LVGL's stock lv_obj is a scrollable card, which is
 * never what a box used for arrangement wants. */
static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(o, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(o, 0, LV_PART_MAIN);
    lv_obj_set_style_text_color(o, C(TOK_FG), LV_PART_MAIN);
    s_nodes++;
    return o;
}

/* A text: its own copy in the user data, one line, as wide as it measures. */
static void raw_text_event(lv_event_t *event)
{
    lv_obj_t *object = lv_event_get_current_target(event);
    const char *text = lv_obj_get_user_data(object);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_GET_SELF_SIZE) {
        lv_point_t *self = lv_event_get_param(event), size;
        lv_text_get_size(&size, text, lv_obj_get_style_text_font(object, LV_PART_MAIN),
                         lv_obj_get_style_text_letter_space(object, LV_PART_MAIN),
                         lv_obj_get_style_text_line_space(object, LV_PART_MAIN), LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        self->x = LV_MAX(self->x, size.x);
        self->y = LV_MAX(self->y, size.y);
    } else if (code == LV_EVENT_DRAW_MAIN) {
        lv_draw_label_dsc_t label;
        lv_draw_label_dsc_init(&label);
        lv_obj_init_draw_label_dsc(object, LV_PART_MAIN, &label);
        label.text = text;
        label.flag = LV_TEXT_FLAG_EXPAND;
        lv_bidi_calculate_align(&label.align, &label.bidi_dir, text);
        lv_area_t box;
        lv_obj_get_content_coords(object, &box);
        lv_draw_label(lv_event_get_layer(event), &label, &box);
    } else if (code == LV_EVENT_DELETE) {
        lv_free(lv_obj_get_user_data(object));
    }
}

static void raw_text_set(lv_obj_t *object, const char *text)
{
    lv_free(lv_obj_get_user_data(object));
    lv_obj_set_user_data(object, lv_strdup(text));
    lv_obj_invalidate(object);
    lv_obj_refresh_self_size(object);
}

static lv_obj_t *raw_text_create(lv_obj_t *parent)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(object, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_user_data(object, lv_strdup(""));
    lv_obj_add_event_cb(object, raw_text_event, LV_EVENT_ALL, NULL);
    return object;
}

/* A one-line text, capped at one line height the way lumilang.c caps it, so the two arms agree about a text's box and
 * not merely about its glyphs. */
static void one_line(lv_obj_t *l)
{
    const lv_font_t *f = lv_obj_get_style_text_font(l, LV_PART_MAIN);
    int32_t lh = lv_font_get_line_height(f) +
                 lv_obj_get_style_text_line_space(l, LV_PART_MAIN);
    int32_t chrome = lv_obj_get_style_pad_top(l, LV_PART_MAIN) +
                     lv_obj_get_style_pad_bottom(l, LV_PART_MAIN) +
                     2 * lv_obj_get_style_border_width(l, LV_PART_MAIN);
    lv_obj_set_style_max_height(l, lh + chrome, LV_PART_MAIN);
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                       uint32_t colour)
{
    lv_obj_t *line = raw_text_create(parent);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_text_font(line, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(line, lv_color_hex(colour), LV_PART_MAIN);
    raw_text_set(line, text);
    s_nodes++;
    return line;
}

/* ------------------------------------------------------------- screens */

static lv_obj_t *build_value(lv_obj_t *scr, const char *time_s)
{
    lv_obj_t *col = box(scr);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(col, PX_0_6MM, LV_PART_MAIN);
    lv_obj_set_style_pad_row(col, PX_0_6MM, LV_PART_MAIN);
    lv_obj_set_size(col, lv_pct(100), lv_pct(100));

    s_time_lbl = label(col, time_s, &hearth_title_22, TOK_FG);
    lv_obj_set_style_radius(s_time_lbl, PX_0_5MM, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_time_lbl, 0, LV_PART_MAIN);
    lv_obj_set_style_opa(s_time_lbl, 255, LV_PART_MAIN);
    lv_obj_set_size(s_time_lbl, lv_pct(100), LV_SIZE_CONTENT);
    one_line(s_time_lbl);
    lv_obj_set_style_text_align(s_time_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    s_note_lbl = label(col, "Tuesday", &hearth_label_14, TOK_MUTED);
    lv_obj_set_style_radius(s_note_lbl, PX_0_5MM, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_note_lbl, 0, LV_PART_MAIN);
    lv_obj_set_style_opa(s_note_lbl, 255, LV_PART_MAIN);
    lv_obj_set_size(s_note_lbl, lv_pct(100), LV_SIZE_CONTENT);
    one_line(s_note_lbl);
    lv_obj_set_style_text_align(s_note_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    return col;
}

/* One key: a plain object, whose theme card look - fill, border, radius,
 * padding - is overwritten here, which is what a hand-written key has to do too. */
static void build_key(lv_obj_t *row, int i)
{
    lv_obj_t *key = lv_obj_create(row);
    lv_obj_remove_flag(key, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(key, C(TOK_SURFACE2), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(key, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_text_color(key, C(TOK_FG), LV_PART_MAIN);
    lv_obj_set_style_shadow_width(key, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(key, C(TOK_SURFACE3), LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_pad_all(key, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(key, PX_0_9MM, LV_PART_MAIN);
    /* The `key` class carries an outline as well as a fill; the label lumilang makes for the text takes only its
     * text paint (UI-19). */
    lv_obj_set_style_border_color(key, C(TOK_OUTLINE), LV_PART_MAIN);
    lv_obj_set_style_border_width(key, 1, LV_PART_MAIN);
    lv_obj_set_style_opa(key, 255, LV_PART_MAIN);
    lv_obj_set_style_text_font(key, &hearth_title_22, LV_PART_MAIN);
    lv_obj_set_size(key, PX_14MM, PX_9MM);
    s_nodes++;

    char t[8];
    snprintf(t, sizeof(t), "%d", i % 10);
    lv_obj_t *digit = raw_text_create(key);
    lv_obj_remove_flag(digit, LV_OBJ_FLAG_SCROLLABLE);
    raw_text_set(digit, t);
    lv_obj_center(digit);
    lv_obj_set_style_opa(digit, 255, LV_PART_MAIN);
    lv_obj_set_style_text_font(digit, &hearth_title_22, LV_PART_MAIN);
    lv_obj_set_style_text_color(digit, C(TOK_FG), LV_PART_MAIN);
    s_nodes++;
}

static lv_obj_t *build_grid(lv_obj_t *scr, int keys, const char *readout)
{
    lv_obj_t *col = box(scr);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(col, PX_1MM, LV_PART_MAIN);
    lv_obj_set_style_pad_row(col, PX_1MM, LV_PART_MAIN);
    lv_obj_set_style_pad_all(col, PX_1MM, LV_PART_MAIN);
    lv_obj_set_size(col, lv_pct(100), lv_pct(100));

    s_read_lbl = label(col, readout, &hearth_title_22, TOK_FG);
    lv_obj_set_style_radius(s_read_lbl, PX_0_5MM, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_read_lbl, 0, LV_PART_MAIN);
    lv_obj_set_style_opa(s_read_lbl, 255, LV_PART_MAIN);
    lv_obj_set_size(s_read_lbl, lv_pct(100), LV_SIZE_CONTENT);
    one_line(s_read_lbl);
    lv_obj_set_style_text_align(s_read_lbl, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);

    lv_obj_t *row = box(col);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(row, PX_1MM, LV_PART_MAIN);
    lv_obj_set_style_pad_row(row, PX_1MM, LV_PART_MAIN);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(row, 1);

    for (int i = 0; i < keys; i++) build_key(row, i);
    return col;
}

/* The list, built the way somebody who has written a long list before writes
 * one: a fixed window of row widgets, recycled as the view moves, and one
 * invisible child at the true end so the container still scrolls the whole
 * distance.
 *
 * This is deliberately the *good* hand-written implementation rather than the
 * obvious one. The obvious one - a widget per row, held - is what most people
 * write, and against it lumilang's virtualisation wins outright past a dozen
 * rows; measuring against it would have flattered lumilang with a comparison it
 * had not earned. Both arms now realise a window, so what is left in the
 * difference is the renderer, which is the question.
 */
static void raw_bind_slot(int k, int item)
{
    lv_obj_t *r = s_slot[k];
    if (item < 0 || item >= s_rows) {
        lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(r, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(r, 0, item * ROW_PITCH);
    snprintf(s_slot_txt[k], sizeof(s_slot_txt[0]), "Item %d", item);
    raw_text_set(s_slot_lbl[k], s_slot_txt[k]);
}

/* Which item the top slot shows, from the scroll offset. A slot is rebound
 * only when the window actually moves, which is what makes a scroll step cost
 * the rows that changed rather than the rows that exist. */
static void raw_resync(void)
{
    int px = (int) lv_obj_get_scroll_y(s_list);
    if (px < 0) px = -px;
    int first = px / ROW_PITCH;
    int last = s_rows - s_win;
    if (last < 0) last = 0;
    if (first > last) first = last;
    if (first == s_first) return;
    s_first = first;
    for (int k = 0; k < s_win; k++) raw_bind_slot(k, first + k);
}

static void raw_scroll_cb(lv_event_t *e)
{
    (void) e;
    raw_resync();
}

static lv_obj_t *build_list(lv_obj_t *scr, int rows, int step)
{
    (void) step;
    lv_obj_t *col = box(scr);
    lv_obj_set_style_pad_column(col, PX_1MM, LV_PART_MAIN);
    lv_obj_set_style_pad_row(col, PX_1MM, LV_PART_MAIN);
    lv_obj_set_style_pad_all(col, PX_1MM, LV_PART_MAIN);
    lv_obj_set_size(col, lv_pct(100), lv_pct(100));

    lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(col, LV_DIR_VER);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLL_MOMENTUM |
                            LV_OBJ_FLAG_SCROLL_ELASTIC |
                            LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_scrollbar_mode(col, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(col, C(TOK_MUTED), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(col, LV_OPA_70, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(col, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(col, PX_1_5MM, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(col, PX_1MM + PX_1_5MM + PX_1MM, LV_PART_MAIN);
    s_list = col;
    s_rows = rows;
    s_first = -1;

    /* The container needs a real height before "how many rows fit" has an
     * answer, and it has one as soon as its parent is laid out. */
    lv_obj_update_layout(col);
    int viewport = (int) lv_obj_get_content_height(col);
    if (viewport < 1) viewport = 1;
    s_win = (viewport + ROW_PITCH - 1) / ROW_PITCH + 1 + 3;   /* visible + 3 */
    if (s_win > RAW_WINDOW_MAX) s_win = RAW_WINDOW_MAX;
    if (s_win > rows) s_win = rows;

    /* One invisible child at the true end, so the container scrolls the whole
     * list's distance rather than the window's. LVGL derives the scroll range
     * from the children present, so this is the only way to say it. */
    int extent = rows > 0 ? (rows - 1) * ROW_PITCH + PX_9MM : 0;
    lv_obj_t *sizer = lv_obj_create(col);
    lv_obj_remove_flag(sizer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sizer, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_style_bg_opa(sizer, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(sizer, 0, LV_PART_MAIN);
    lv_obj_set_size(sizer, 1, 1);
    lv_obj_set_pos(sizer, 0, extent > 0 ? extent - 1 : 0);

    for (int k = 0; k < s_win; k++) {
        lv_obj_t *r = box(col);
        lv_obj_add_flag(r, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_color(r, C(TOK_SURFACE2), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(r, PX_0_9MM, LV_PART_MAIN);
        lv_obj_set_style_border_color(r, C(TOK_OUTLINE), LV_PART_MAIN);
        lv_obj_set_style_border_width(r, 1, LV_PART_MAIN);
        lv_obj_set_style_opa(r, 255, LV_PART_MAIN);
        lv_obj_set_style_pad_all(r, PX_1MM, LV_PART_MAIN);
        lv_obj_set_size(r, lv_pct(100), PX_9MM);
        s_slot[k] = r;

        lv_obj_t *l = label(r, "", &hearth_body_17, TOK_FG);
        lv_obj_set_size(l, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(l, 1);
        one_line(l);
        s_slot_lbl[k] = l;
    }
    lv_obj_add_event_cb(col, raw_scroll_cb, LV_EVENT_SCROLL, NULL);
    raw_resync();
    if (s_first != 0) { s_first = 0; for (int k = 0; k < s_win; k++) raw_bind_slot(k, k); }
    return col;
}

/* ------------------------------------------------------------- the arm */

#if LV_USE_SCALE   /* the dial screens need lv_scale; an image without it (lvglcmp chip, tier 0) builds the rest */
/* One dial as the firmware drew a `scale` node until UI-124: an lv_scale on a plain object's look, its parts as
 * apply_scale_style() and build_scale() set them (lumilang_dial.inc, lumilang_build.inc at 15ac9e2). @req UI-124 */
static lv_obj_t *build_dial(lv_obj_t *screen, bool knurl, int count, int index)
{
    scale_screen_dial_t dial = scale_screen_dial(knurl, count, index);
    lv_obj_t *scale = lv_scale_create(screen);
    lv_obj_remove_flag(scale, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(scale, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(scale, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(scale, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scale, 0, LV_PART_MAIN);
    lv_color_t ring = knurl ? C(KNURL_COLOR) : C(TOK_SURFACE3);
    lv_color_t major = knurl ? C(KNURL_COLOR) : C(TOK_FG), minor = knurl ? C(KNURL_COLOR) : C(TOK_MUTED);
    lv_obj_set_style_line_color(scale, ring, LV_PART_MAIN);
    lv_obj_set_style_arc_color(scale, ring, LV_PART_MAIN);
    lv_obj_set_style_line_color(scale, major, LV_PART_INDICATOR);
    lv_obj_set_style_line_color(scale, minor, LV_PART_ITEMS);
    lv_obj_set_style_arc_width(scale, dial.width, LV_PART_MAIN);
    lv_obj_set_style_line_width(scale, dial.width, LV_PART_MAIN);
    lv_obj_set_style_line_width(scale, dial.width, LV_PART_INDICATOR);
    lv_obj_set_style_line_width(scale, dial.width, LV_PART_ITEMS);
    lv_obj_set_style_length(scale, dial.length, LV_PART_INDICATOR);
    lv_obj_set_style_length(scale, dial.length * 3 / 5, LV_PART_ITEMS);
    lv_scale_set_mode(scale, LV_SCALE_MODE_ROUND_INNER);
    lv_scale_set_label_show(scale, dial.labels);
    lv_scale_set_range(scale, dial.min, dial.max);
    lv_scale_set_total_tick_count(scale, (uint32_t) dial.ticks);
    lv_scale_set_major_tick_every(scale, (uint32_t) dial.major_every);
    int span = ((dial.to - dial.from) % 360 + 360) % 360;
    lv_scale_set_angle_range(scale, (uint32_t) (span ? span : 360));
    lv_scale_set_rotation(scale, dial.from);
    lv_obj_set_size(scale, dial.diameter, dial.diameter);
    lv_obj_set_pos(scale, dial.centre_x - dial.diameter / 2, dial.centre_y - dial.diameter / 2);
    s_nodes++;
    return scale;
}
#endif

void arm_prepare(cmp_screen_t screen, int n)
{
    s_screen = screen;
    s_n = n;
    ARM_WIDGETS(screen, widgets_prepare(screen, n));
}

/* A no-op, and that is the finding rather than an omission: hoisting is a
 * property of documents, and hand-written code has none. Both forms of the
 * lumilang fixture must draw the pixels this arm draws either way. */
void arm_set_hoist(bool on) { (void) on; }

/* Refused rather than ignored. There is no hand-written twin for a shipped
 * document, and an arm that quietly drew something else would put a number in
 * a table under the wrong name. */
void arm_set_files(const char *doc, const char *state)
{
    (void) doc; (void) state;
    fprintf(stderr, "lvglcmp: the raw arm has no hand-written twin for a "
                    "document off the disk; run this scenario on the lumilang "
                    "arm alone\n");
    exit(2);
}

void arm_set_state2(const char *state) { arm_set_files(NULL, state); }
void arm_set_scroll_id(const char *id) { arm_set_files(id, NULL); }

void arm_build(void)
{
    ARM_WIDGETS(s_screen, { widgets_build(); return; });
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *scr = lv_obj_create(NULL);
    ground(scr);
    s_nodes = 0;
    switch (s_screen) {
    case SCREEN_VALUE:
        snprintf(s_time_txt, sizeof(s_time_txt), "%02d:%02d:%02d", 12, 0, 0);
        build_value(scr, s_time_txt);
        break;
    case SCREEN_GRID:
        snprintf(s_read_txt, sizeof(s_read_txt), "%d", 1000);
        build_grid(scr, s_n, s_read_txt);
        break;
    case SCREEN_LIST:
        build_list(scr, s_n, 0);
        break;
    case SCREEN_SCALE41:
    case SCREEN_KNURL121:
#if LV_USE_SCALE
        for (int index = 0; index < s_n; index++) build_dial(scr, s_screen == SCREEN_KNURL121, s_n, index);
#endif
        break;
    default: break;
    }
    lv_screen_load(scr);
    if (old && old != scr) lv_obj_delete(old);
    /* Lay the tree out INSIDE the measured region, because lumilang does.
     *
     * This line is a correction, and the number it corrects was already
     * quoted. lumilang_load() ends in lv_obj_update_layout() (build_screen),
     * so LVGL's whole layout pass fell inside the toggled region for the
     * lumilang arm and outside it - in the driver's untoggled settle() - for
     * this one. Both arms lay the same tree out and both pay for it; only one
     * of them was being charged, which made every build-instruction ratio in
     * the LumiLang-versus-LVGL report an overstatement. Found by
     * #183's differential profile, which is the measurement that supersedes
     * the affected figures. */
    lv_obj_update_layout(scr);
}

/* The whole point of a hand-written screen: a value changes, one widget is
 * told, nothing is rebuilt and nothing is allocated. */
void arm_update(int step)
{
    ARM_WIDGETS(s_screen, { widgets_update(step); return; });
    switch (s_screen) {
    case SCREEN_VALUE:
        snprintf(s_time_txt, sizeof(s_time_txt), "%02d:%02d:%02d",
                 12, (step / 60) % 60, step % 60);
        raw_text_set(s_time_lbl, s_time_txt);
        break;
    case SCREEN_GRID:
        snprintf(s_read_txt, sizeof(s_read_txt), "%d", 1000 + step);
        raw_text_set(s_read_lbl, s_read_txt);
        break;
    case SCREEN_LIST:
        /* Item 0 changed. A recycler tells the slot that is showing it, if
         * one is - which is the whole point of holding a window: the update
         * is O(1) in the list's length either way. */
        if (s_n > 0 && s_first == 0 && s_win > 0) {
            snprintf(s_slot_txt[0], sizeof(s_slot_txt[0]), "Item 0%s",
                     step ? "*" : "");
            raw_text_set(s_slot_lbl[0], s_slot_txt[0]);
        }
        break;
    case SCREEN_SCALE41:
    case SCREEN_KNURL121:
        break;   /* a dial has no state */
    default: break;
    }
}

void arm_scroll(int px)
{
    if (!s_list) return;
    lv_obj_scroll_to_y(s_list, px, LV_ANIM_OFF);
    /* Same correction as arm_build(): lumilang's virt_resync() ends in
     * lv_obj_update_layout(), so the scroll comparison had one arm's layout
     * inside the measured region and the other's outside it. */
    lv_obj_update_layout(s_list);
}

/* The settings sheet reduced to what decides a frame's cost: full-screen, opaque, on lv_layer_top(), scrollable. LVGL draws
 * the screen under it for every invalid area however opaque it is (v9.4.0 src/core/lv_refr.c). @req UI-22 */
#define SHEET_ROWS   13         /* what the shipped settings document has */
#define SHEET_ROW_H  40
static lv_obj_t *s_sheet;

void arm_set_sheet(bool on) { (void) on; }

void arm_sheet_open(void)
{
    lv_obj_t *o = lv_obj_create(lv_layer_top());
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(o, lv_pct(100), lv_pct(100));
    lv_obj_align(o, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x11161c), LV_PART_MAIN);
    lv_obj_set_style_pad_all(o, 6, 0);
    lv_obj_set_style_pad_row(o, 6, 0);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(o, LV_DIR_VER);

    for (int row_index = 0; row_index < SHEET_ROWS; row_index++) {
        lv_obj_t *row = lv_obj_create(o);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(row, lv_pct(100), SHEET_ROW_H);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x1c2430), LV_PART_MAIN);
    }
    s_sheet = o;
}

/* The screen's children, not the screen: v9.4.0 dereferences NULL on a parentless remove_flag (fixed in v9.6.0,
 * lvgl/lvgl#10104). */
void arm_sheet_cover(void)
{
    lv_obj_t *screen = lv_screen_active();
    uint32_t child_count = lv_obj_get_child_count(screen);
    for (uint32_t child_index = 0; child_index < child_count; child_index++)
        lv_obj_add_flag(lv_obj_get_child(screen, (int32_t) child_index), LV_OBJ_FLAG_HIDDEN);
}

void arm_sheet_scroll(int px) { lv_obj_scroll_by(s_sheet, 0, -px, LV_ANIM_OFF); }

void arm_swap(cmp_screen_t to, int n)
{
    /* A hand-written screen swap is what it always was: build the other
     * screen and let the old one go. There is no document to re-parse and
     * nothing retained from the outgoing screen, which is the whole of the
     * difference this scenario exists to price. */
    s_screen = to;
    s_n = n;
    arm_build();
}

void arm_teardown(void)
{
    ARM_WIDGETS(s_screen, { widgets_teardown(); return; });
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *blank = lv_obj_create(NULL);
    lv_screen_load(blank);
    if (old && old != blank) lv_obj_delete(old);
    s_time_lbl = s_note_lbl = s_read_lbl = s_list = NULL;
    memset(s_slot, 0, sizeof(s_slot));
    memset(s_slot_lbl, 0, sizeof(s_slot_lbl));
    s_win = 0;
    s_first = -1;
}

/* None, and that is the comparison: this screen is code. */
const char *arm_document(void) { return NULL; }

int arm_nodes(void)
{
    ARM_WIDGETS(s_screen, return widgets_nodes());
    return s_nodes;
}

void arm_frame(void) { lv_refr_now(NULL); }
