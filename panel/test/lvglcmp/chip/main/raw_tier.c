/* The raw arm's widgets for each tier (features.json): one screen holding each LVGL widget and draw feature that is
 * the counterpart of a LumiLang feature of the tier, written as a hand-written app would, drawn once. It is the flash
 * a raw app at that feature level links; its picture is not compared with anything. The functions named raw_* do a
 * job LumiLang does in its engine and are counted with LVGL (features.json "raw"); the rest is screen content. */
#include <string.h>
#include "sdkconfig.h"
#include "lvgl.h"
#include "lumilang_fonts.h"
#if LVGLCMP_TIER > 0
#include "images/icons_compiled.h"
#endif

/* A box ramp: LVGL's own radial gradient with a middle stop, and the conic one where LumiLang's fill has it. */
static void ramp_boxes(lv_obj_t *screen)
{
    static lv_grad_dsc_t radial;
    lv_color_t stops[3] = {lv_color_hex(0x102040), lv_color_hex(0x3080ff), lv_color_hex(0xffffff)};
    lv_grad_init_stops(&radial, stops, NULL, NULL, 3);
    lv_grad_radial_init(&radial, LV_GRAD_CENTER, LV_GRAD_CENTER, LV_GRAD_RIGHT, LV_GRAD_BOTTOM, LV_GRAD_EXTEND_PAD);
    lv_obj_set_style_bg_grad(lv_obj_create(screen), &radial, 0);
#if !CONFIG_IDF_TARGET_ESP32C3
    static lv_grad_dsc_t conic;
    lv_grad_init_stops(&conic, stops, NULL, NULL, 3);
    lv_grad_conical_init(&conic, LV_GRAD_CENTER, LV_GRAD_CENTER, 0, 360, LV_GRAD_EXTEND_PAD);
    lv_obj_set_style_bg_grad(lv_obj_create(screen), &conic, 0);
#endif
}

#if LVGLCMP_TIER > 0
#define RAW_DRAG_STEP 20

static void slide_x(void *object, int32_t offset) { lv_obj_set_style_translate_x(object, offset, 0); }

/* Shapes drawn by hand in a draw event: a box, a text, an arc, a line, and from tier 2 a triangle. */
static void raw_draw_shapes(lv_event_t *event)
{
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_draw_rect_dsc_t box;
    lv_draw_rect_dsc_init(&box);
    box.radius = 8;
    box.bg_color = lv_color_hex(0x204080);
    box.border_width = 2;
    lv_area_t area = {120, 10, 220, 60};
    lv_draw_rect(layer, &box, &area);
    lv_draw_label_dsc_t text;
    lv_draw_label_dsc_init(&text);
    text.text = "21.5";
    text.font = &hearth_label_14;
    lv_draw_label(layer, &text, &area);
    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.center.x = 200; arc.center.y = 160; arc.radius = 40; arc.start_angle = 0; arc.end_angle = 270; arc.width = 6;
    lv_draw_arc(layer, &arc);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.p1.x = 0; line.p1.y = 0; line.p2.x = 100; line.p2.y = 60; line.width = 3; line.round_end = 1;
    lv_draw_line(layer, &line);
#if LVGLCMP_TIER > 1
    lv_draw_triangle_dsc_t triangle;
    lv_draw_triangle_dsc_init(&triangle);
    triangle.p[0].x = 10; triangle.p[0].y = 200; triangle.p[1].x = 60; triangle.p[1].y = 120; triangle.p[2].x = 110; triangle.p[2].y = 200;
    triangle.color = lv_color_hex(0x3080ff);
    lv_draw_triangle(layer, &triangle);
#endif
}

static void raw_drag_snap(void *part, int32_t x) { lv_obj_set_x(part, x); }

/* A dragged part: follows the finger along x, eases to the nearest step on release. */
static void raw_drag_event(lv_event_t *event)
{
    lv_obj_t *part = lv_event_get_target_obj(event);
    int32_t x = lv_obj_get_x_aligned(part);
    if (lv_event_get_code(event) == LV_EVENT_PRESSING) {
        lv_point_t moved;
        lv_indev_get_vect(lv_indev_active(), &moved);
        lv_obj_set_x(part, x + moved.x);
        return;
    }
    lv_anim_t snap;
    lv_anim_init(&snap);
    lv_anim_set_var(&snap, part);
    lv_anim_set_values(&snap, x, (x + RAW_DRAG_STEP / 2) / RAW_DRAG_STEP * RAW_DRAG_STEP);
    lv_anim_set_duration(&snap, 150);
    lv_anim_set_exec_cb(&snap, raw_drag_snap);
    lv_anim_set_path_cb(&snap, lv_anim_path_ease_out);
    lv_anim_start(&snap);
}
#endif

#if LVGLCMP_TIER > 1
static void key_read(lv_indev_t *indev, lv_indev_data_t *data) { (void) indev; data->state = LV_INDEV_STATE_RELEASED; }
#endif

void raw_tier_screen(void)
{
    lv_obj_t *screen = lv_obj_create(NULL);
    lv_screen_load(screen);
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_ROW_WRAP);
    ramp_boxes(screen);

#if LVGLCMP_TIER > 0
    /* text in every face the image ships, wrapped and cut with an ellipsis */
    static const lv_font_t *const FACES[] = {&hearth_display_62, &hearth_numeral_44, &hearth_title_22,
                                             &hearth_body_17, &hearth_label_14, &hearth_caption_12,
                                             &icons_regular_24, &icons_fill_24};
    for (size_t index = 0; index < sizeof FACES / sizeof FACES[0]; index++) {
        lv_obj_t *text = lv_label_create(screen);
        lv_obj_set_style_text_font(text, FACES[index], 0);
        lv_label_set_text(text, index < 6 ? "21.5 \xc2\xb0" "C Wohnzimmer" : "\xee\x80\x92");
        lv_label_set_long_mode(text, index & 1 ? LV_LABEL_LONG_MODE_WRAP : LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(text, 120);
    }
    /* a button with a press look that transitions */
    static const lv_style_prop_t PROPS[] = {LV_STYLE_BG_COLOR, 0};
    static lv_style_transition_dsc_t fade;
    lv_style_transition_dsc_init(&fade, PROPS, lv_anim_path_ease_out, 120, 0, NULL);
    static lv_style_t pressed;
    lv_style_init(&pressed);
    lv_style_set_bg_color(&pressed, lv_color_hex(0x204080));
    lv_style_set_transition(&pressed, &fade);
    lv_obj_t *button = lv_button_create(screen);
    lv_obj_add_style(button, &pressed, LV_STATE_PRESSED);
    lv_label_set_text(lv_label_create(button), "OK");
    /* an arc with a knob, a line, a tinted icon */
    lv_obj_t *arc = lv_arc_create(screen);
    lv_arc_set_value(arc, 40);
    static const lv_point_precise_t POINTS[] = {{0, 0}, {40, 30}, {80, 0}};
    lv_obj_t *line = lv_line_create(screen);
    lv_line_set_points(line, POINTS, 3);
    lv_obj_set_style_line_rounded(line, true, 0);
    lumilang_icon_t held = 0;
    const lv_image_dsc_t *icon = icons_compiled.get("lightbulb", 9, &held);
    lv_obj_t *image = lv_image_create(screen);
    if (icon) lv_image_set_src(image, icon);
    lv_obj_set_style_image_recolor(image, lv_color_hex(0xffa000), 0);
    lv_obj_set_style_image_recolor_opa(image, LV_OPA_COVER, 0);
    /* a motion */
    lv_anim_t motion;
    lv_anim_init(&motion);
    lv_anim_set_var(&motion, button);
    lv_anim_set_values(&motion, 0, 20);
    lv_anim_set_duration(&motion, 300);
    lv_anim_set_exec_cb(&motion, slide_x);
    lv_anim_set_path_cb(&motion, lv_anim_path_ease_in_out);
    lv_anim_start(&motion);
    /* a scale with a needle */
    lv_obj_t *scale = lv_scale_create(screen);
    lv_scale_set_mode(scale, LV_SCALE_MODE_ROUND_INNER);
    lv_scale_set_total_tick_count(scale, 41);
    lv_scale_set_major_tick_every(scale, 5);
    lv_obj_t *needle = lv_line_create(scale);
    lv_scale_set_line_needle_value(scale, needle, 50, 30);
    /* shapes drawn by hand, a dragged part */
    lv_obj_t *canvas = lv_obj_create(screen);
    lv_obj_set_size(canvas, 240, 210);
    lv_obj_add_event_cb(canvas, raw_draw_shapes, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_t *knob = lv_obj_create(screen);
    lv_obj_add_flag(knob, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_event_cb(knob, raw_drag_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(knob, raw_drag_event, LV_EVENT_RELEASED, NULL);
#endif

#if LVGLCMP_TIER > 1
    lv_bar_set_value(lv_bar_create(screen), 60, LV_ANIM_OFF);
    lv_slider_set_value(lv_slider_create(screen), 30, LV_ANIM_OFF);
    lv_obj_add_state(lv_switch_create(screen), LV_STATE_CHECKED);
    lv_obj_t *field = lv_textarea_create(screen);
    lv_textarea_set_one_line(field, true);
    lv_textarea_set_password_mode(field, true);
    lv_obj_t *keyboard = lv_keyboard_create(screen);
    lv_keyboard_set_textarea(keyboard, field);
    /* a box with a soft shadow and a gradient, a rotated scaled image, translucent shapes */
    lv_obj_t *card = lv_obj_create(screen);
    lv_obj_set_style_shadow_width(card, 16, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_50, 0);
    lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_color(card, lv_color_hex(0x102040), 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_t *turned = lv_image_create(screen);
    if (icon) lv_image_set_src(turned, icon);
    lv_image_set_rotation(turned, 450);
    lv_image_set_scale(turned, 384);
    lv_obj_set_style_opa(canvas, LV_OPA_70, 0);
    /* keypad focus */
    lv_group_t *group = lv_group_create();
    lv_group_add_obj(group, button);
    lv_group_add_obj(group, field);
    lv_indev_t *keys = lv_indev_create();
    lv_indev_set_type(keys, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(keys, key_read);
    lv_indev_set_group(keys, group);
#endif
}
