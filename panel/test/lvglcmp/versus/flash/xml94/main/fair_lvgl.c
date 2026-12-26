/* Fair-pair LVGL 9.4 arm: the value, keypad, list and dial screens built from XML read from flash at runtime (FAIR_XML 1,
 * lv_xml) or from the same tree written in C (FAIR_XML 0, the pixel reference); each drawn and hashed; a tap on a key and a
 * drag on the list drive the input paths. Lab measurement only. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "fair_common.h"
#include "ground.h"
#if FAIR_CLIMATE
#include "climate.h"
#endif

#define TOK_BG 0x181008
#define TOK_SURFACE2 0x312821
#define TOK_SURFACE3 0x423831
#define TOK_FG 0xF7EFEF
#define TOK_MUTED 0xCEB2A5
#define TOK_OUTLINE 0x5A4942

LV_FONT_DECLARE(hearth_title_22)
LV_FONT_DECLARE(hearth_label_14)
LV_FONT_DECLARE(hearth_body_17)

static int32_t s_touch_x, s_touch_y;
static bool s_touch_down;
static lv_subject_t s_time, s_note, s_readout;
static char s_time_text[16], s_note_text[16], s_readout_text[16];

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    data->point.x = s_touch_x;
    data->point.y = s_touch_y;
    data->state = s_touch_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void frame(void)
{
    s_tick_ms += 33;
    lv_timer_handler();
    lv_refr_now(NULL);
}

static void ground(lv_obj_t *object) { ground_of(object, &hearth_body_17); }

#if FAIR_XML
#define XML(name) extern const char name##_xml[] asm("_binary_" #name "_xml_start");
XML(value) XML(key) XML(keypad) XML(row) XML(list) XML(dial)
#if FAIR_CLIMATE
XML(room) XML(climate)
#endif
static void build(lv_obj_t *screen, const char *name)
{
    lv_xml_create(screen, name, NULL);
}
#else
/* The XML's tree, written in C: every attribute the XML sets, in its order. */
static lv_obj_t *plain(lv_obj_t *parent)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(object, 0, 0);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_set_style_radius(object, 0, 0);
    return object;
}
static lv_obj_t *page(lv_obj_t *screen)
{
    lv_obj_t *object = plain(screen);
    lv_obj_set_size(object, lv_pct(100), lv_pct(100));
    return object;
}
static lv_obj_t *text(lv_obj_t *parent, lv_subject_t *subject, const lv_font_t *font, uint32_t colour, lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_bind_text(label, subject, NULL);
    lv_obj_set_width(label, lv_pct(100));
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(colour), 0);
    lv_obj_set_style_text_align(label, align, 0);
    return label;
}
static lv_style_t s_key, s_row;
static void styles(void)
{
    lv_style_init(&s_key);
    lv_style_set_bg_color(&s_key, lv_color_hex(TOK_SURFACE2)); lv_style_set_bg_opa(&s_key, 255); lv_style_set_radius(&s_key, 6);
    lv_style_set_border_color(&s_key, lv_color_hex(TOK_OUTLINE)); lv_style_set_border_width(&s_key, 1); lv_style_set_pad_all(&s_key, 0);
    lv_style_init(&s_row);
    lv_style_set_bg_color(&s_row, lv_color_hex(TOK_SURFACE2)); lv_style_set_bg_opa(&s_row, 255); lv_style_set_radius(&s_row, 6);
    lv_style_set_border_color(&s_row, lv_color_hex(TOK_OUTLINE)); lv_style_set_border_width(&s_row, 1); lv_style_set_pad_all(&s_row, 6);
}
static void build(lv_obj_t *screen, const char *name)
{
    lv_obj_t *root = page(screen);
    if (!strcmp(name, "value")) {
        lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_flex_main_place(root, LV_FLEX_ALIGN_CENTER, 0);
        lv_obj_set_style_flex_cross_place(root, LV_FLEX_ALIGN_CENTER, 0);
        lv_obj_set_style_flex_track_place(root, LV_FLEX_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_row(root, 4, 0);
        text(root, &s_time, &hearth_title_22, TOK_FG, LV_TEXT_ALIGN_CENTER);
        text(root, &s_note, &hearth_label_14, TOK_MUTED, LV_TEXT_ALIGN_CENTER);
    } else if (!strcmp(name, "keypad")) {
        lv_obj_set_style_pad_all(root, 6, 0);
        lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(root, 6, 0);
        text(root, &s_readout, &hearth_title_22, TOK_FG, LV_TEXT_ALIGN_RIGHT);
        lv_obj_t *keys = plain(root);
        lv_obj_set_width(keys, lv_pct(100));
        lv_obj_set_height(keys, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(keys, 1);
        lv_obj_set_flex_flow(keys, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(keys, 6, 0);
        lv_obj_set_style_pad_column(keys, 6, 0);
        for (int key_index = 0; key_index < 24; key_index++) {
            lv_obj_t *key = lv_button_create(keys);
            lv_obj_set_width(key, 83);
            lv_obj_set_height(key, 54);
            lv_obj_add_style(key, &s_key, 0);
            lv_obj_t *digit = lv_label_create(key);
            lv_label_set_text_fmt(digit, "%d", key_index % 10);
            lv_obj_set_align(digit, LV_ALIGN_CENTER);
            lv_obj_set_style_text_font(digit, &hearth_title_22, 0);
            lv_obj_set_style_text_color(digit, lv_color_hex(TOK_FG), 0);
        }
    } else if (!strcmp(name, "list")) {
        lv_obj_add_flag(root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_all(root, 6, 0);
        lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(root, 6, 0);
        for (int row_index = 0; row_index < 50; row_index++) {
            lv_obj_t *row = lv_obj_create(root);
            lv_obj_set_width(row, lv_pct(100));
            lv_obj_set_height(row, 54);
            lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_style(row, &s_row, 0);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_style_flex_cross_place(row, LV_FLEX_ALIGN_CENTER, 0);
            lv_obj_set_style_flex_track_place(row, LV_FLEX_ALIGN_CENTER, 0);
            lv_obj_t *label = lv_label_create(row);
            lv_label_set_text_fmt(label, "Item %d", row_index);
            lv_obj_set_flex_grow(label, 1);
        }
    } else {
        lv_obj_t *scale = lv_scale_create(root);
        lv_obj_set_pos(scale, 90, 10);
        lv_obj_set_size(scale, 300, 300);
        lv_scale_set_mode(scale, LV_SCALE_MODE_ROUND_INNER);
        lv_scale_set_min_value(scale, 0);
        lv_scale_set_max_value(scale, 80);
        lv_scale_set_total_tick_count(scale, 41);
        lv_scale_set_major_tick_every(scale, 5);
        lv_scale_set_label_show(scale, true);
        lv_scale_set_angle_range(scale, 270);
        lv_scale_set_rotation(scale, 135);
        lv_obj_remove_flag(scale, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(scale, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(scale, 0, 0);
        lv_obj_set_style_border_width(scale, 0, 0);
        lv_obj_set_style_pad_all(scale, 0, 0);
        lv_obj_set_style_radius(scale, 0, 0);
        lv_obj_set_style_arc_color(scale, lv_color_hex(TOK_SURFACE3), 0);
        lv_obj_set_style_line_color(scale, lv_color_hex(TOK_SURFACE3), 0);
        lv_obj_set_style_arc_width(scale, 3, 0);
        lv_obj_set_style_line_width(scale, 3, 0);
        lv_obj_set_style_line_color(scale, lv_color_hex(TOK_FG), LV_PART_INDICATOR);
        lv_obj_set_style_line_width(scale, 3, LV_PART_INDICATOR);
        lv_obj_set_style_length(scale, 18, LV_PART_INDICATOR);
        lv_obj_set_style_text_font(scale, &hearth_body_17, LV_PART_INDICATOR);
        lv_obj_set_style_text_color(scale, lv_color_hex(TOK_FG), LV_PART_INDICATOR);
        lv_obj_set_style_line_color(scale, lv_color_hex(TOK_MUTED), LV_PART_ITEMS);
        lv_obj_set_style_line_width(scale, 3, LV_PART_ITEMS);
        lv_obj_set_style_length(scale, 10, LV_PART_ITEMS);
    }
}
#endif

static void screen(const char *name)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *screen = NULL;
#if FAIR_CLIMATE
    if (!strcmp(name, "climate")) {
        climate_values();
#if FAIR_XML
        climate_xml_init();
        screen = climate_xml_screen(room_xml, climate_xml);
#else
        screen = climate_screen();
#endif
    }
#endif
    if (!screen) {
        screen = lv_obj_create(NULL);
        ground(screen);
        build(screen, name);
    }
    lv_screen_load(screen);
    if (old) lv_obj_delete(old);
    printf("@@FAIR {\"screen\":\"%s\",\"loaded\":0,\"nodes\":%d}\n", name, (int) lv_obj_get_child_count_by_type(screen, NULL));
    for (int settle = 0; settle < 3; settle++) frame();
    shot_open(name);
    lv_obj_invalidate(screen);
    lv_refr_now(NULL);
    shot_close(name);
}

void app_main(void)
{
    lv_display_t *display = open_display();
    lv_indev_t *pointer = lv_indev_create();
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, touch_read);
#if FAIR_CLIMATE   /* the first screen after start, as each RAM figure of the page */
    size_t before = ram_used();
    screen("climate");
    printf("@@FAIR {\"screen\":\"climate\",\"ram\":%d}\n", (int) (ram_used() - before));
#endif
    lv_subject_init_string(&s_time, s_time_text, NULL, sizeof s_time_text, "12:00:00");
    lv_subject_init_string(&s_note, s_note_text, NULL, sizeof s_note_text, "Tuesday");
    lv_subject_init_string(&s_readout, s_readout_text, NULL, sizeof s_readout_text, "1000");
#if FAIR_XML
    lv_xml_register_font(NULL, "title", &hearth_title_22);
    lv_xml_register_font(NULL, "label", &hearth_label_14);
    lv_xml_register_font(NULL, "body", &hearth_body_17);
    lv_xml_register_subject(NULL, "time", &s_time);
    lv_xml_register_subject(NULL, "note", &s_note);
    lv_xml_register_subject(NULL, "readout", &s_readout);
    const char *names[] = {"value", "key", "keypad", "row", "list", "dial"};
    const char *texts[] = {value_xml, key_xml, keypad_xml, row_xml, list_xml, dial_xml};
    for (int index = 0; index < 6; index++)
        if (lv_xml_register_component_from_data(names[index], texts[index]) != LV_RESULT_OK)
            printf("@@FAIR {\"refused\":\"%s\"}\n", names[index]);
#else
    styles();
#endif
    screen("value");
    screen("keypad");
    s_touch_x = 60, s_touch_y = 80, s_touch_down = true; frame(); frame();
    s_touch_down = false; frame();
    screen("list");
    for (int step = 0; step <= 10; step++) { s_touch_x = 240, s_touch_y = 250 - step * 15, s_touch_down = step < 10; frame(); }
    for (int settle = 0; settle < 3; settle++) frame();
    s_hash = 2166136261u; lv_obj_invalidate(lv_screen_active()); frame();
    printf("@@FAIR {\"screen\":\"list-dragged\",\"hash\":\"%08lx\"}\n", (unsigned long) s_hash);
    screen("dial");
    printf("@@FAIR {\"done\":1}\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
