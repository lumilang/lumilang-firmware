#pragma once
/* The page's ground, one for the measured screens and the flash programs: flat, unscrollable, the theme's two colours. */
#include "lvgl.h"
static inline void ground_of(lv_obj_t *object, const lv_font_t *font)
{
    lv_obj_set_style_bg_color(object, lv_color_hex(0x181008), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(0xF7EFEF), 0);
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_radius(object, 0, 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}
