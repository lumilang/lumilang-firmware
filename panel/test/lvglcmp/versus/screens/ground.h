#pragma once
/* What the measured screens and the flash programs share: the page's ground, the look of a key and a row, the keys. LVGL is built
 * without a theme, so a new object has no background, border, corner or padding to take away. */
#include "lvgl.h"
static inline void ground_of(lv_obj_t *object, const lv_font_t *font)
{
    lv_obj_set_style_bg_color(object, lv_color_hex(0x181008), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(0xF7EFEF), 0);
    lv_obj_set_style_text_font(object, font, 0);
}

/* What a key and a row look like. A label's text starts at the top, so `height` and the font give the padding that centres it. */
static inline void card_look(lv_style_t *style, int32_t height, const lv_font_t *font)
{
    lv_style_init(style);
    lv_style_set_bg_color(style, lv_color_hex(0x312821)); lv_style_set_bg_opa(style, LV_OPA_COVER);
    lv_style_set_radius(style, 6);
    lv_style_set_border_color(style, lv_color_hex(0x5A4942)); lv_style_set_border_width(style, 1);
    lv_style_set_text_font(style, font);
    lv_style_set_height(style, height);
    lv_style_set_pad_top(style, (height - lv_font_get_line_height(font)) / 2 - 1);
}

/* The keys as a grid of labels, five to a row. */
static inline void key_grid(lv_obj_t *screen, int32_t top, int keys, const lv_font_t *font)
{
    lv_obj_t *grid = lv_obj_create(screen);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(grid, 6, top);
    lv_obj_set_size(grid, 468, 314 - top);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(grid, 6, 0);
    lv_obj_set_style_pad_column(grid, 6, 0);
    static lv_style_t key_style;
    card_look(&key_style, 54, font);
    lv_style_set_width(&key_style, 83);
    lv_style_set_text_align(&key_style, LV_TEXT_ALIGN_CENTER);
    for (int key = 0; key < keys; key++) {
        lv_obj_t *label = lv_label_create(grid);
        lv_obj_add_flag(label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(label, &key_style, 0);
        lv_label_set_text_fmt(label, "%d", key % 10);
    }
}
