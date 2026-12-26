/* The three screens in plain LVGL C: stock lv_obj and lv_label, the look set by style calls. */
#include <stdio.h>
#include "lvgl.h"
#include "lumilang_fonts.h"

#define BG       0x181008
#define SURFACE2 0x312821
#define FG       0xF7EFEF
#define MUTED    0xCEB2A5
#define OUTLINE  0x5A4942

/* A plain box for arrangement: no scroll, no click, no theme card look. */
static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *font, uint32_t colour, lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_width(l, lv_pct(100));
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    lv_obj_set_style_text_align(l, align, 0);
    return l;
}

void screen_value(lv_obj_t *screen)
{
    lv_obj_t *col = box(screen);
    lv_obj_set_size(col, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 4, 0);
    lv_obj_set_style_pad_column(col, 4, 0);
    text(col, "12:00:00", &hearth_title_22, FG, LV_TEXT_ALIGN_CENTER);
    text(col, "Tuesday", &hearth_label_14, MUTED, LV_TEXT_ALIGN_CENTER);
}

void screen_keypad(lv_obj_t *screen, int keys)
{
    lv_obj_t *col = box(screen);
    lv_obj_set_size(col, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_all(col, 6, 0);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_set_style_pad_column(col, 6, 0);
    text(col, "1000", &hearth_title_22, FG, LV_TEXT_ALIGN_RIGHT);
    lv_obj_t *row = box(col);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(row, 1);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(row, 6, 0);
    lv_obj_set_style_pad_column(row, 6, 0);
    static lv_style_t key_style, digit_style;
    lv_style_init(&key_style);
    lv_style_set_bg_color(&key_style, lv_color_hex(SURFACE2)); lv_style_set_bg_opa(&key_style, LV_OPA_COVER);
    lv_style_set_radius(&key_style, 6); lv_style_set_border_color(&key_style, lv_color_hex(OUTLINE));
    lv_style_set_border_width(&key_style, 1); lv_style_set_pad_all(&key_style, 0);
    lv_style_set_width(&key_style, 83); lv_style_set_height(&key_style, 54);
    lv_style_init(&digit_style);
    lv_style_set_text_font(&digit_style, &hearth_title_22); lv_style_set_text_color(&digit_style, lv_color_hex(FG));
    lv_style_set_align(&digit_style, LV_ALIGN_CENTER);
    for (int key_index = 0; key_index < keys; key_index++) {
        lv_obj_t *key = lv_obj_create(row);
        lv_obj_remove_flag(key, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(key, &key_style, 0);
        lv_obj_t *label = lv_label_create(key);
        lv_label_set_text_fmt(label, "%d", key_index % 10);
        lv_obj_add_style(label, &digit_style, 0);
    }
}

void screen_list(lv_obj_t *screen, int rows)
{
    lv_obj_t *list = box(screen);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_size(list, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list, 6, 0);
    lv_obj_set_style_pad_row(list, 6, 0);
    for (int row_index = 0; row_index < rows; row_index++) {
        lv_obj_t *row = box(list);
        lv_obj_set_size(row, lv_pct(100), 54);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_color(row, lv_color_hex(SURFACE2), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 6, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(OUTLINE), 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_pad_all(row, 6, 0);
        lv_obj_t *label = lv_label_create(row);
        lv_label_set_text_fmt(label, "Item %d", row_index);
        lv_obj_set_flex_grow(label, 1);
    }
}
