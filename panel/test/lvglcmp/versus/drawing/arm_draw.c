/* lvglcmp arm: the drawing cases (README.md beside this file) in plain LVGL C. OWN 0: one object per part. OWN 1: what an LVGL
 * developer writes to draw many parts cheaply, a draw event for the meter's cells and one for each clipped tile. The case is
 * $DRAWCASE; the values come from the same state files the LumiLang arm is handed, parsed before any measured region. @req MEA-24 */
#ifndef OWN
#define OWN 0
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "cmp_arm.h"
#include "lumilang_fonts.h"
#include "touch_pointer.h"

#define BG 0x181008
#define S2 0x312821
#define S3 0x423831
#define FG 0xF7EFEF
#define MUTED 0xCEB2A5
#define LINE 0x5A4942
#define ACC 0xE8A05A
#define THEME_ACCENT 0xFFA66B   /* what the LumiLang theme paints a bar's indicator */

typedef struct { int v[8]; char t[8][12]; int sel, tick; } values_t;
static values_t s_value[2], s_now;
static char s_case[16];

static const char *find(const char *json, const char *key)
{
    char quoted[24];
    snprintf(quoted, sizeof quoted, "\"%s\":", key);
    const char *at = strstr(json, quoted);
    return at ? at + strlen(quoted) : NULL;
}
static void number(const char *json, const char *key, int *out) { const char *at = find(json, key); if (at) *out = atoi(at); }
static void text(const char *json, const char *key, char *out) { const char *at = find(json, key); if (at) sscanf(at, "\"%11[^\"]", out); }
static void parse(const char *path, values_t *out)
{
    char json[2048] = {0}, key[16];
    FILE *file = fopen(path, "rb");
    if (!file || !fread(json, 1, sizeof json - 1, file)) { fprintf(stderr, "no %s\n", path); exit(2); }
    fclose(file);
    for (int i = 0; i < 8; i++) {
        if (!strncmp(s_case, "reuse", 5)) {
            snprintf(key, sizeof key, "c%d.temp", i); text(json, key, out->t[i]);
            snprintf(key, sizeof key, "c%d.v", i); number(json, key, &out->v[i]);
        } else {
            snprintf(key, sizeof key, "t%d", i); text(json, key, out->t[i]);
            snprintf(key, sizeof key, !strcmp(s_case, "clip") ? "h%d" : "v%d", i); number(json, key, &out->v[i]);
        }
    }
    number(json, "sel", &out->sel);
    number(json, "t", &out->tick);
}

const char *arm_name(void) { return "c"; }
void arm_init(void) {}
void arm_set_files(const char *doc, const char *state)
{
    (void) doc;
    snprintf(s_case, sizeof s_case, "%s", getenv("DRAWCASE"));
    parse(state, &s_value[0]);
    s_value[1] = s_value[0];
}
void arm_set_state2(const char *state) { s_value[1] = s_value[0]; parse(state, &s_value[1]); }
void arm_prepare(cmp_screen_t screen, int n) { (void) screen; (void) n; }

/* ---- the screens */
static lv_obj_t *s_label[8], *s_bar[8], *s_arc[6], *s_cell[160], *s_meter;

static lv_obj_t *plain(lv_obj_t *parent, int32_t w, int32_t h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(o, w, h);
    return o;
}
static void fill_style(lv_style_t *s, uint32_t colour, int32_t radius)
{
    lv_style_init(s);
    lv_style_set_bg_color(s, lv_color_hex(colour)); lv_style_set_bg_opa(s, LV_OPA_COVER);
    lv_style_set_radius(s, radius);
}
static lv_obj_t *wrap(lv_obj_t *screen, int32_t pad)
{
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_all(screen, pad, 0);
    lv_obj_set_style_pad_row(screen, pad, 0);
    lv_obj_set_style_pad_column(screen, pad, 0);
    return screen;
}
static void centred_column(lv_obj_t *o)
{
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
}

/* One room card, the component as C writes it: a function and shared styles. */
static lv_style_t card_style, name_style, temp_style, track_style, level_style;
static void card_create(lv_obj_t *parent, int i, const char *name)
{
    lv_obj_t *card = plain(parent, 112, 151);
    lv_obj_add_style(card, &card_style, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_t *title = lv_label_create(card);
    lv_obj_add_style(title, &name_style, 0);
    lv_label_set_text(title, name);
    s_label[i] = lv_label_create(card);
    lv_obj_add_style(s_label[i], &temp_style, 0);
    lv_label_set_text(s_label[i], s_now.t[i]);
    s_bar[i] = lv_bar_create(card);
    lv_obj_set_size(s_bar[i], LV_PCT(100), 10);
    lv_obj_add_style(s_bar[i], &track_style, 0);
    lv_obj_add_style(s_bar[i], &level_style, LV_PART_INDICATOR);
    lv_bar_set_value(s_bar[i], s_now.v[i], LV_ANIM_OFF);
}
static void screen_reuse(lv_obj_t *screen)
{
    static const char *const names[] = {"Hall", "Kitchen", "Study", "Attic", "Bath", "Bedroom", "Garage", "Garden"};
    fill_style(&card_style, S2, 10);
    lv_style_set_border_width(&card_style, 1); lv_style_set_border_color(&card_style, lv_color_hex(LINE));
    lv_style_set_pad_all(&card_style, 8); lv_style_set_pad_row(&card_style, 8);
    lv_style_init(&name_style); lv_style_set_text_font(&name_style, &hearth_label_14); lv_style_set_text_color(&name_style, lv_color_hex(MUTED));
    lv_style_init(&temp_style); lv_style_set_text_font(&temp_style, &hearth_title_22); lv_style_set_text_color(&temp_style, lv_color_hex(FG));
    fill_style(&track_style, S3, 5);
    fill_style(&level_style, THEME_ACCENT, 5);
    wrap(screen, 6);
    for (int i = 0; i < 8; i++) card_create(screen, i, names[i]);
}

#if OWN
/* One object a tile: the rounded rectangle is drawn three times, each time with the layer's clip area held to the rows that have
 * that colour, so no clip_corner and no layer buffer is needed. */
static void tile_draw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    int i = (int) (intptr_t) lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t box, was = layer->_clip_area;
    lv_obj_get_coords(o, &box);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = 24;
    const lv_area_t part[3] = {{box.x1, box.y1 + 30, box.x2, box.y2 - s_now.v[i]}, {box.x1, box.y1, box.x2, box.y1 + 29},
                               {box.x1, box.y2 - s_now.v[i] + 1, box.x2, box.y2}};
    const uint32_t colour[3] = {S2, S3, ACC};
    for (int p = 0; p < 3; p++) {
        if (!lv_area_intersect(&layer->_clip_area, &was, &part[p])) continue;
        dsc.bg_color = lv_color_hex(colour[p]);
        lv_draw_rect(layer, &dsc, &box);
    }
    layer->_clip_area = was;
}
#endif
static void screen_clip(lv_obj_t *screen)
{
    static lv_style_t tile, head, fill;
    fill_style(&tile, S2, 24);
    fill_style(&head, S3, 0);
    fill_style(&fill, ACC, 0);
    wrap(screen, 6);
    for (int i = 0; i < 6; i++) {
#if OWN
        s_bar[i] = plain(screen, 152, 151);
        lv_obj_add_event_cb(s_bar[i], tile_draw, LV_EVENT_DRAW_MAIN, (void *) (intptr_t) i);
#else
        lv_obj_t *box = plain(screen, 152, 151);
        lv_obj_add_style(box, &tile, 0);
        lv_obj_set_style_clip_corner(box, true, 0);
        lv_obj_t *top = plain(box, 152, 30);
        lv_obj_add_style(top, &head, 0);
        s_bar[i] = plain(box, 152, s_now.v[i]);
        lv_obj_add_style(s_bar[i], &fill, 0);
        lv_obj_align(s_bar[i], LV_ALIGN_BOTTOM_LEFT, 0, 0);
#endif
    }
}

static void screen_arcs(lv_obj_t *screen)
{
    static lv_style_t track, swept, num;
    lv_style_init(&track); lv_style_set_arc_color(&track, lv_color_hex(S3)); lv_style_set_arc_width(&track, 12); lv_style_set_arc_rounded(&track, true);
    lv_style_init(&swept); lv_style_set_arc_color(&swept, lv_color_hex(ACC)); lv_style_set_arc_width(&swept, 12); lv_style_set_arc_rounded(&swept, true);
    lv_style_init(&num); lv_style_set_text_font(&num, &hearth_title_22); lv_style_set_text_color(&num, lv_color_hex(FG));
    wrap(screen, 6);
    for (int i = 0; i < 6; i++) {
        lv_obj_t *cell = plain(screen, 152, 151);
        s_arc[i] = lv_arc_create(cell);
        lv_obj_remove_flag(s_arc[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(s_arc[i], 140, 140);
        lv_obj_center(s_arc[i]);
        lv_arc_set_bg_angles(s_arc[i], 135, 45);
        lv_obj_add_style(s_arc[i], &track, 0);
        lv_obj_add_style(s_arc[i], &swept, LV_PART_INDICATOR);
        lv_arc_set_value(s_arc[i], s_now.v[i]);
        s_label[i] = lv_label_create(s_arc[i]);
        lv_obj_add_style(s_label[i], &num, 0);
        lv_obj_center(s_label[i]);
        lv_label_set_text_fmt(s_label[i], "%d", s_now.v[i]);
    }
}

static int cell_kind(const values_t *v, int c, int i) { return v->sel == c * 10 + i ? 2 : 10 - i <= (c * 7 + v->tick) % 11; }
static const uint32_t CELL[] = {S2, ACC, FG};
#if OWN
static void meter_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = 4;
    for (int c = 0; c < 16; c++) for (int i = 0; i < 10; i++) {
        lv_area_t a = {2 + c * 30, 12 + i * 30, 27 + c * 30, 37 + i * 30};
        if (a.y1 > layer->_clip_area.y2 || a.y2 < layer->_clip_area.y1 || a.x1 > layer->_clip_area.x2 || a.x2 < layer->_clip_area.x1) continue;
        dsc.bg_color = lv_color_hex(CELL[cell_kind(&s_now, c, i)]);
        lv_draw_rect(layer, &dsc, &a);
    }
}
#endif
static void screen_meter(lv_obj_t *screen)
{
#if OWN
    s_meter = plain(screen, 480, 320);
    lv_obj_add_event_cb(s_meter, meter_draw, LV_EVENT_DRAW_MAIN, NULL);
#else
    static lv_style_t cell, lit, mark;
    fill_style(&cell, S2, 4);
    lv_style_init(&lit); lv_style_set_bg_color(&lit, lv_color_hex(ACC));
    lv_style_init(&mark); lv_style_set_bg_color(&mark, lv_color_hex(FG));
    for (int c = 0; c < 16; c++) for (int i = 0; i < 10; i++) {
        lv_obj_t *o = plain(screen, 26, 26);
        lv_obj_set_pos(o, 2 + c * 30, 12 + i * 30);
        lv_obj_add_style(o, &cell, 0);
        lv_obj_add_style(o, &lit, LV_STATE_USER_1);
        lv_obj_add_style(o, &mark, LV_STATE_USER_2);
        int kind = cell_kind(&s_now, c, i);
        if (kind) lv_obj_add_state(o, kind == 2 ? LV_STATE_USER_2 : LV_STATE_USER_1);
        s_cell[c * 10 + i] = o;
    }
#endif
}

static void screen_grad(lv_obj_t *screen)
{
    static const uint32_t ends[4][2] = {{0x7A2E1D, 0xD9822B}, {0x14363F, 0x2F8F83}, {0x2B2350, 0x8E5BB5}, {0x3C4A17, 0x9DB13A}};
    static lv_style_t card[4], big;
    lv_obj_set_style_bg_grad_color(screen, lv_color_hex(S3), 0);
    lv_obj_set_style_bg_grad_dir(screen, LV_GRAD_DIR_VER, 0);
    lv_style_init(&big); lv_style_set_text_font(&big, &hearth_title_22); lv_style_set_text_color(&big, lv_color_hex(FG));
    wrap(screen, 6);
    for (int i = 0; i < 4; i++) {
        fill_style(&card[i], ends[i][0], 16);
        lv_style_set_bg_grad_color(&card[i], lv_color_hex(ends[i][1]));
        lv_style_set_bg_grad_dir(&card[i], LV_GRAD_DIR_HOR);
        lv_obj_t *o = plain(screen, 231, 151);
        lv_obj_add_style(o, &card[i], 0);
        centred_column(o);
        s_label[i] = lv_label_create(o);
        lv_obj_add_style(s_label[i], &big, 0);
        lv_label_set_text(s_label[i], s_now.t[i]);
    }
}

static void screen_shadow(lv_obj_t *screen)
{
    static lv_style_t card, big;
    fill_style(&card, S2, 12);
    lv_style_set_shadow_color(&card, lv_color_hex(0)); lv_style_set_shadow_opa(&card, LV_OPA_50);
    lv_style_set_shadow_width(&card, 24); lv_style_set_shadow_offset_y(&card, 6);
    lv_style_init(&big); lv_style_set_text_font(&big, &hearth_title_22); lv_style_set_text_color(&big, lv_color_hex(FG));
    lv_obj_set_style_bg_color(screen, lv_color_hex(MUTED), 0);
    wrap(screen, 21);
    for (int i = 0; i < 6; i++) {
        lv_obj_t *o = plain(screen, 132, 126);
        lv_obj_add_style(o, &card, 0);
        centred_column(o);
        s_label[i] = lv_label_create(o);
        lv_obj_add_style(s_label[i], &big, 0);
        lv_label_set_text(s_label[i], s_now.t[i]);
    }
}

void arm_build(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *screen = lv_obj_create(NULL);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    s_now = s_value[0];
    if (!strncmp(s_case, "reuse", 5)) screen_reuse(screen);
    else if (!strcmp(s_case, "clip")) screen_clip(screen);
    else if (!strcmp(s_case, "arcs")) screen_arcs(screen);
    else if (!strcmp(s_case, "meter")) screen_meter(screen);
    else if (!strcmp(s_case, "grad")) screen_grad(screen);
    else screen_shadow(screen);
    lv_screen_load(screen);
    if (old && old != screen) lv_obj_delete(old);
    lv_obj_update_layout(screen);
}

/* A new set of values: only what differs from what is shown is set, as an application keeps it. */
/* Only the cells that changed are told. */
static void meter_update(const values_t *next, const values_t *was)
{
    for (int c = 0; c < 16; c++) {
#if OWN
        int first = -1, last = -1;   /* one invalid area a column: LVGL keeps 32, past them it redraws the screen */
#endif
        for (int i = 0; i < 10; i++) {
            int kind = cell_kind(next, c, i), before = cell_kind(was, c, i);
            if (kind == before) continue;
#if OWN
            if (first < 0) first = i;
            last = i;
#else
            lv_obj_t *o = s_cell[c * 10 + i];
            lv_obj_remove_state(o, LV_STATE_USER_1 | LV_STATE_USER_2);
            if (kind) lv_obj_add_state(o, kind == 2 ? LV_STATE_USER_2 : LV_STATE_USER_1);
#endif
        }
#if OWN
        if (first < 0) continue;
        lv_area_t a = {2 + c * 30, 12 + first * 30, 27 + c * 30, 37 + last * 30};
        lv_obj_invalidate_area(s_meter, &a);
#endif
    }
}

void arm_update(int step)
{
    values_t next = s_value[step % 2], was = s_now;
    s_now = next;
    if (!strcmp(s_case, "meter")) {
        meter_update(&next, &was);
        return;
    }
    for (int i = 0; i < 8; i++) {
        if (strcmp(next.t[i], was.t[i]) && s_label[i]) lv_label_set_text(s_label[i], next.t[i]);
        if (next.v[i] == was.v[i]) continue;
        if (!strncmp(s_case, "reuse", 5)) lv_bar_set_value(s_bar[i], next.v[i], LV_ANIM_OFF);
        else if (!strcmp(s_case, "arcs")) { lv_arc_set_value(s_arc[i], next.v[i]); lv_label_set_text_fmt(s_label[i], "%d", next.v[i]); }
        else if (!strcmp(s_case, "clip")) {
#if OWN
            lv_area_t box, moved;   /* only the rows between the old and the new level */
            lv_obj_get_coords(s_bar[i], &box);
            lv_area_set(&moved, box.x1, box.y2 - LV_MAX(next.v[i], was.v[i]), box.x2, box.y2 - LV_MIN(next.v[i], was.v[i]) + 1);
            lv_obj_invalidate_area(s_bar[i], &moved);
#else
            lv_obj_set_height(s_bar[i], next.v[i]);
#endif
        }
    }
}

void arm_frame(void) { lv_refr_now(NULL); }
void arm_scroll(int px) { (void) px; }
void arm_swap(cmp_screen_t to, int n) { (void) to; (void) n; arm_build(); }
void arm_set_sheet(bool on) { (void) on; }
void arm_sheet_open(void) {}
void arm_sheet_cover(void) {}
void arm_sheet_scroll(int px) { (void) px; }
void arm_set_scroll_id(const char *id) { (void) id; }
void arm_set_hoist(bool on) { (void) on; }
const char *arm_document(void) { return NULL; }
void arm_teardown(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *blank = lv_obj_create(NULL);
    lv_screen_load(blank);
    if (old && old != blank) lv_obj_delete(old);
}
int arm_nodes(void) { return 0; }
void arm_touch_open(void) { touch_pointer_open(NULL); }
void widgets_scroll_to(int px) { (void) px; }
int widgets_scroll_offset(int *first) { *first = 0; return 0; }
