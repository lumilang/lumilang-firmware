/*
 * One walker, both arms.
 *
 * The framebuffer hash says whether two screens are the same picture; it does
 * not say where they stopped being the same. This does: every object's class,
 * its laid-out rectangle, and the handful of style properties that decide
 * what it looks like, in tree order. Diffing two of these turns "the hashes
 * differ" into "the second label is one pixel taller, and here is its font".
 *
 * It is deliberately generic LVGL - no lumilang.h, no ids, nothing an arm could
 * answer differently - so that a difference in the dump is a difference in
 * the tree and never a difference in the dumper.
 */
#include <stdio.h>
#include <string.h>

#include "lvgl.h"

static const char *class_name(const lv_obj_t *o)
{
    const lv_obj_class_t *c = lv_obj_get_class(o);
    if (c == &lv_label_class)  return "label";
    if (c == &lv_button_class) return "button";
    if (c == &lv_image_class)  return "image";
    if (c == &lv_obj_class)    return "obj";
    return "other";
}

static void walk(lv_obj_t *o, int depth)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_color_t bg = lv_obj_get_style_bg_color(o, LV_PART_MAIN);
    lv_color_t tc = lv_obj_get_style_text_color(o, LV_PART_MAIN);
    const void *font = lv_obj_get_style_text_font(o, LV_PART_MAIN);
    const char *txt = lv_obj_check_type(o, &lv_label_class)
                    ? lv_label_get_text(o) : "";
    printf("@@T {\"d\":%d,\"cls\":\"%s\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,"
           "\"bg\":\"%02X%02X%02X\",\"bgopa\":%d,\"fg\":\"%02X%02X%02X\","
           "\"font\":\"%p\",\"r\":%d,\"bw\":%d,\"hidden\":%d,\"text\":\"%s\"}\n",
           depth, class_name(o), (int) a.x1, (int) a.y1,
           (int) lv_area_get_width(&a), (int) lv_area_get_height(&a),
           bg.red, bg.green, bg.blue,
           (int) lv_obj_get_style_bg_opa(o, LV_PART_MAIN),
           tc.red, tc.green, tc.blue, font,
           (int) lv_obj_get_style_radius(o, LV_PART_MAIN),
           (int) lv_obj_get_style_border_width(o, LV_PART_MAIN),
           lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) ? 1 : 0, txt);
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) walk(lv_obj_get_child(o, i), depth + 1);
}

void cmp_dump_tree(void)
{
    lv_obj_t *scr = lv_screen_active();
    if (scr) walk(scr, 0);
    fflush(stdout);
}
