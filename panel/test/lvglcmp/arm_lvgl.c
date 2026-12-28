/*
 * The LVGL arm: the suite's screens as an LVGL developer writes them. The clock, the keypad and the list are the comparison
 * page's own (versus/screens/screens.c), one copy for both: a key and a row are one lv_label with a shared style, every row is
 * an object, and LVGL is built without a theme, so no setter undoes one. Built with screens_own.c and CMP_OWN=1 it is the `own`
 * arm: the keys are one lv_buttonmatrix and the rows one lv_table, LVGL's widgets that draw many parts as one object. The dials
 * and the sheet are here; the widget screens are in widgets_native.c. @req CAP-3 MEA-25
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "cmp_arm.h"
#include "ground.h"
#include "lumilang_fonts.h"
#include "raw_palette.h"
#include "scale_screens.h"

#ifndef CMP_OWN
#define CMP_OWN 0
#endif

void screen_value(lv_obj_t *screen);
void screen_keypad(lv_obj_t *screen, int keys);
lv_obj_t *screen_list(lv_obj_t *screen, int rows);

static cmp_screen_t s_screen;
static int s_n;
static lv_obj_t *s_list, *s_sheet;

const char *arm_name(void) { return CMP_OWN ? "own" : "lvgl"; }

/* Nothing to resolve: the faces are the generated tables, the colours are numbers. */
void arm_init(void) {}

void arm_prepare(cmp_screen_t screen, int n)
{
    s_screen = screen;
    s_n = n;
    ARM_WIDGETS(screen, widgets_prepare(screen, n));
}

/* Hoisting is a property of documents; hand-written code has none. */
void arm_set_hoist(bool on) { (void) on; }

void arm_set_files(const char *doc, const char *state)
{
    (void) doc; (void) state;
    fprintf(stderr, "lvglcmp: the LVGL arm has no hand-written twin for a document off the disk\n");
    exit(2);
}

void arm_set_state2(const char *state) { arm_set_files(NULL, state); }
void arm_set_scroll_id(const char *id) { arm_set_files(id, NULL); }

/* One dial as lv_scale draws it, with the looks LumiLang's `scale` node is given. @req UI-124 */
static void build_dial(lv_obj_t *screen, bool knurl, int count, int index)
{
    static lv_style_t main_style, major_style, minor_style;
    static bool made;
    scale_screen_dial_t dial = scale_screen_dial(knurl, count, index);
    if (!made) {
        made = true;
        lv_color_t ring = lv_color_hex(knurl ? KNURL_COLOR : TOK_SURFACE3);
        lv_style_init(&main_style);
        lv_style_set_line_color(&main_style, ring);
        lv_style_set_arc_color(&main_style, ring);
        lv_style_set_arc_width(&main_style, dial.width);
        lv_style_set_line_width(&main_style, dial.width);
        lv_style_init(&major_style);
        lv_style_set_line_color(&major_style, lv_color_hex(knurl ? KNURL_COLOR : TOK_FG));
        lv_style_set_line_width(&major_style, dial.width);
        lv_style_set_length(&major_style, dial.length);
        lv_style_init(&minor_style);
        lv_style_set_line_color(&minor_style, lv_color_hex(knurl ? KNURL_COLOR : TOK_MUTED));
        lv_style_set_line_width(&minor_style, dial.width);
        lv_style_set_length(&minor_style, dial.length * 3 / 5);
    }
    lv_obj_t *scale = lv_scale_create(screen);
    lv_obj_remove_flag(scale, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(scale, &main_style, LV_PART_MAIN);
    lv_obj_add_style(scale, &major_style, LV_PART_INDICATOR);
    lv_obj_add_style(scale, &minor_style, LV_PART_ITEMS);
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
}

void arm_build(void)
{
    ARM_WIDGETS(s_screen, { widgets_build(); return; });
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *screen = lv_obj_create(NULL);
    ground_of(screen, &hearth_body_17);
    s_list = NULL;
    switch (s_screen) {
    case SCREEN_VALUE: screen_value(screen); break;
    case SCREEN_GRID:  screen_keypad(screen, s_n); break;
    case SCREEN_LIST:  s_list = screen_list(screen, s_n); break;
    default:
        for (int index = 0; index < s_n; index++) build_dial(screen, s_screen == SCREEN_KNURL121, s_n, index);
    }
    lv_screen_load(screen);
    if (old && old != screen) lv_obj_delete(old);
    lv_obj_update_layout(screen);   /* inside the region, as lumilang_load() lays out inside its */
}

/* A value changes: one widget is told. */
void arm_update(int step)
{
    ARM_WIDGETS(s_screen, { widgets_update(step); return; });
    lv_obj_t *first = lv_obj_get_child(lv_screen_active(), 0);
    if (s_screen == SCREEN_VALUE) lv_label_set_text_fmt(first, "12:%02d:%02d", step / 60 % 60, step % 60);
    else if (s_screen == SCREEN_GRID) lv_label_set_text_fmt(first, "%d", 1000 + step);
    else if (s_screen == SCREEN_LIST && s_n > 0) {
#if CMP_OWN
        lv_table_set_cell_value(s_list, 0, 0, step ? "Item 0*" : "Item 0");
#else
        lv_label_set_text(lv_obj_get_child(s_list, 0), step ? "Item 0*" : "Item 0");
#endif
    }
}

void arm_scroll(int px)
{
    if (!s_list) return;
    lv_obj_scroll_to_y(s_list, px, LV_ANIM_OFF);
    lv_obj_update_layout(s_list);   /* lumilang's virt_resync() ends in a layout pass too */
}

/* The settings sheet: full-screen, opaque, on lv_layer_top(), scrollable. @req UI-22 */
#define SHEET_ROWS  13
#define SHEET_ROW_H 40

void arm_set_sheet(bool on) { (void) on; }

void arm_sheet_open(void)
{
    static lv_style_t sheet, row_style;
    lv_style_init(&sheet);
    lv_style_set_size(&sheet, lv_pct(100), lv_pct(100));
    lv_style_set_bg_opa(&sheet, LV_OPA_COVER);
    lv_style_set_bg_color(&sheet, lv_color_hex(0x11161c));
    lv_style_set_pad_all(&sheet, 6);
    lv_style_set_pad_row(&sheet, 6);
    lv_style_set_layout(&sheet, LV_LAYOUT_FLEX);
    lv_style_set_flex_flow(&sheet, LV_FLEX_FLOW_COLUMN);
    lv_style_init(&row_style);
    lv_style_set_size(&row_style, lv_pct(100), SHEET_ROW_H);
    lv_style_set_radius(&row_style, 4);
    lv_style_set_bg_opa(&row_style, LV_OPA_COVER);
    lv_style_set_bg_color(&row_style, lv_color_hex(0x1c2430));
    s_sheet = lv_obj_create(lv_layer_top());
    lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(s_sheet, &sheet, LV_PART_MAIN);
    lv_obj_set_scroll_dir(s_sheet, LV_DIR_VER);
    for (int index = 0; index < SHEET_ROWS; index++) {
        lv_obj_t *row = lv_obj_create(s_sheet);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_style(row, &row_style, LV_PART_MAIN);
    }
}

void arm_sheet_cover(void)
{
    lv_obj_t *screen = lv_screen_active();
    uint32_t child_count = lv_obj_get_child_count(screen);
    for (uint32_t child = 0; child < child_count; child++)
        lv_obj_add_flag(lv_obj_get_child(screen, (int32_t) child), LV_OBJ_FLAG_HIDDEN);
}

void arm_sheet_scroll(int px) { lv_obj_scroll_by(s_sheet, 0, -px, LV_ANIM_OFF); }

/* A hand-written screen swap: build the other screen and let the old one go. */
void arm_swap(cmp_screen_t to, int n)
{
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
    s_list = NULL;
}

const char *arm_document(void) { return NULL; }

static int objects(const lv_obj_t *object)
{
    int count = 1;
    uint32_t children = lv_obj_get_child_count(object);
    for (uint32_t child = 0; child < children; child++) count += objects(lv_obj_get_child(object, (int32_t) child));
    return count;
}

int arm_nodes(void)
{
    ARM_WIDGETS(s_screen, return widgets_nodes());
    return objects(lv_screen_active()) - 1;
}

void arm_frame(void) { lv_refr_now(NULL); }
