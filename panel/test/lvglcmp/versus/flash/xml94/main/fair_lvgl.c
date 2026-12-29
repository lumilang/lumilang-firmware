/* Fair-pair LVGL 9.4 arm: the value, keypad, list and dial screens built from XML read from flash at runtime (FAIR_XML 1,
 * lv_xml) or from the same tree written in C (FAIR_XML 0, the pixel reference); each drawn and hashed; a tap on a key and a
 * drag on the list drive the input paths. Lab measurement only. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "fair_common.h"
#if FAIR_PEAK
#include "ram_peak.h"
#endif
#include "ground.h"
#if FAIR_CLIMATE
#include "climate.h"
#endif

#define TOK_SURFACE3 0x423831
#define TOK_FG 0xF7EFEF
#define TOK_MUTED 0xCEB2A5

LV_FONT_DECLARE(hearth_title_22)
LV_FONT_DECLARE(hearth_label_14)
LV_FONT_DECLARE(hearth_body_17)
LV_FONT_DECLARE(hearth_caption_12)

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

#if FAIR_XML
#define XML(name) extern const char name##_xml[] asm("_binary_" #name "_xml_start");
XML(value) XML(keypad) XML(list) XML(dial)
#if FAIR_CLIMATE
XML(room) XML(climate)
#endif
static lv_obj_t *build(const char *name)
{
    return lv_xml_create_screen(name);
}
#else
/* The XML's screens, written in C (versus/screens/screens.c), their texts bound to subjects. */
static void bound(lv_obj_t *label, const lv_font_t *font, lv_subject_t *subject)
{
    lv_obj_set_style_text_font(label, font, 0);
    lv_label_bind_text(label, subject, NULL);
}

static void clock_screen(lv_obj_t *screen)
{
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(screen, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(screen, 4, 0);
    bound(lv_label_create(screen), &hearth_title_22, &s_time);
    lv_obj_t *day = lv_label_create(screen);
    lv_obj_set_style_text_color(day, lv_color_hex(TOK_MUTED), 0);
    bound(day, &hearth_label_14, &s_note);
}

static void keypad_screen(lv_obj_t *screen)
{
    int32_t top = 6 + lv_font_get_line_height(&hearth_title_22) + 6;
    lv_obj_t *readout = lv_label_create(screen);
    lv_obj_align(readout, LV_ALIGN_TOP_RIGHT, -6, 6);
    bound(readout, &hearth_title_22, &s_readout);
    key_grid(screen, top, 24, &hearth_title_22);
}

static void list_screen(lv_obj_t *screen)
{
    lv_obj_t *list = lv_obj_create(screen);
    lv_obj_set_size(list, 480, 320);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list, 6, 0);
    lv_obj_set_style_pad_right(list, 21, 0);
    lv_obj_set_style_pad_row(list, 6, 0);
    static lv_style_t bar_style, row_style;
    lv_style_init(&bar_style);
    lv_style_set_width(&bar_style, 9); lv_style_set_pad_right(&bar_style, 6); lv_style_set_pad_ver(&bar_style, 6);
    lv_style_set_radius(&bar_style, LV_RADIUS_CIRCLE);
    lv_style_set_bg_color(&bar_style, lv_color_hex(TOK_MUTED)); lv_style_set_bg_opa(&bar_style, LV_OPA_70);
    lv_obj_add_style(list, &bar_style, LV_PART_SCROLLBAR);
    card_look(&row_style, 54, &hearth_body_17);
    lv_style_set_width(&row_style, 480 - 6 - 21);
    lv_style_set_pad_hor(&row_style, 6);
    for (int index = 0; index < 50; index++) {
        lv_obj_t *row = lv_label_create(list);
        lv_obj_add_style(row, &row_style, 0);
        lv_label_set_text_fmt(row, "Item %d", index);
    }
}

static void dial_screen(lv_obj_t *screen)
{
    lv_obj_t *scale = lv_scale_create(screen);
    lv_obj_set_size(scale, 300, 300);
    lv_obj_center(scale);
    lv_scale_set_mode(scale, LV_SCALE_MODE_ROUND_INNER);
    lv_scale_set_range(scale, 0, 80);
    lv_scale_set_total_tick_count(scale, 41);
    lv_scale_set_major_tick_every(scale, 5);
    lv_scale_set_angle_range(scale, 270);
    lv_scale_set_rotation(scale, 135);
    lv_obj_set_style_arc_color(scale, lv_color_hex(TOK_SURFACE3), 0);
    lv_obj_set_style_arc_width(scale, 3, 0);
    lv_obj_set_style_line_width(scale, 3, 0);
    lv_obj_set_style_line_color(scale, lv_color_hex(TOK_FG), LV_PART_INDICATOR);
    lv_obj_set_style_line_width(scale, 3, LV_PART_INDICATOR);
    lv_obj_set_style_length(scale, 18, LV_PART_INDICATOR);
    lv_obj_set_style_line_color(scale, lv_color_hex(TOK_MUTED), LV_PART_ITEMS);
    lv_obj_set_style_line_width(scale, 3, LV_PART_ITEMS);
    lv_obj_set_style_length(scale, 10, LV_PART_ITEMS);
}

static lv_obj_t *build(const char *name)
{
    static const struct { const char *name; void (*make)(lv_obj_t *screen); } SCREENS[] = {
        {"value", clock_screen}, {"keypad", keypad_screen}, {"list", list_screen}, {"dial", dial_screen}};
    lv_obj_t *screen = lv_obj_create(NULL);
    ground_of(screen, &hearth_body_17);
    for (int index = 0; index < 4; index++) if (!strcmp(name, SCREENS[index].name)) SCREENS[index].make(screen);
    return screen;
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
    if (!screen) screen = build(name);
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
    /* LumiLang cannot leave caption_12 out, so every program links it (versus.py same_faces) */
    const lv_font_t *volatile caption = &hearth_caption_12;
    (void) caption;
    lv_indev_t *pointer = lv_indev_create();
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, touch_read);
#if FAIR_CLIMATE   /* the first screen after start, as each RAM figure of the page */
    size_t before = ram_used();
#if FAIR_PEAK
    peak_start();
#endif
    screen("climate");
    printf("@@FAIR {\"screen\":\"climate\",\"ram\":%d}\n", (int) (ram_used() - before));
#if FAIR_PEAK
    printf("@@FAIR {\"screen\":\"climate\",\"peak\":%u}\n", (unsigned) peak_stop(before));
#endif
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
    const char *names[] = {"value", "keypad", "list", "dial"};
    const char *texts[] = {value_xml, keypad_xml, list_xml, dial_xml};
    for (int index = 0; index < 4; index++)
        if (lv_xml_register_component_from_data(names[index], texts[index]) != LV_RESULT_OK)
            printf("@@FAIR {\"refused\":\"%s\"}\n", names[index]);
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
