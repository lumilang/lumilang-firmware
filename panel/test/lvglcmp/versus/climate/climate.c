/* The room-climate screen in LVGL C (9.6): one arc, one chart, four switches, one button matrix; the landscape and the smoke are
 * two objects that draw themselves. Values are subjects, so whatever sets one redraws only what shows it. */
#include "climate.h"

static const climate_shape_t SCENE[] = {
    {38, 180, 44, 44, 22, 0xFFE09A},                                                                  /* sun */
    {150, 190, 46, 13, 11, 0x8F9CBD}, {162, 180, 22, 22, 11, 0x8F9CBD},                               /* cloud */
    {-70, 206, 230, 230, 192, 0x6D8F7A}, {70, 214, 260, 260, 192, 0x48775C},                          /* far hills */
    {37, 258, 6, 24, 0, 0x5B4030}, {22, 222, 36, 42, 18, 0x2B6A4D},                                   /* trees */
    {178, 262, 5, 22, 0, 0x5B4030}, {166, 232, 29, 36, 18, 0x2B6A4D},
    {126, 218, 10, 24, 0, 0x8C4A3A}, {74, 226, 74, 34, 14, 0xB4533C}, {82, 246, 58, 42, 0, 0xFBEED6}, /* chimney, roof, wall */
    {90, 256, 14, 14, 0, 0x8A5A3C}, {92, 258, 10, 10, 0, 0xFFC14D},                                   /* windows, door */
    {120, 256, 14, 14, 0, 0x8A5A3C}, {122, 258, 10, 10, 0, 0xFFC14D},
    {106, 264, 11, 24, 4, 0x8A5A3C},
    {-90, 284, 384, 300, 192, 0x2F5A45},                                                              /* the hill in front */
};

/* ------------------------------------------------------------ the look: constant, so it stays in flash */

#define RGB(hex) LV_COLOR_MAKE((hex) >> 16, (hex) >> 8 & 0xFF, (hex) & 0xFF)
#define STYLE(name, ...) \
    static const lv_style_const_prop_t name##_props[] = {__VA_ARGS__, LV_STYLE_CONST_PROPS_END}; \
    static LV_STYLE_CONST_INIT(name, name##_props)
#define FILL(hex, corner) LV_STYLE_CONST_BG_COLOR(RGB(hex)), LV_STYLE_CONST_BG_OPA(LV_OPA_COVER), LV_STYLE_CONST_RADIUS(corner)
#define WORDS(font, hex, align) LV_STYLE_CONST_TEXT_FONT(&font), LV_STYLE_CONST_TEXT_COLOR(RGB(hex)), LV_STYLE_CONST_TEXT_ALIGN(align)
#define RING(hex) LV_STYLE_CONST_ARC_WIDTH(12), LV_STYLE_CONST_ARC_ROUNDED(true), LV_STYLE_CONST_ARC_COLOR(RGB(hex))

static const lv_grad_dsc_t DUSK = {
    .stops = {{RGB(0x17335A), LV_OPA_COVER, 0}, {RGB(0x6F7EA6), LV_OPA_COVER, 127}, {RGB(0xF6B27C), LV_OPA_COVER, 255}},
    .stops_count = 3, .dir = LV_GRAD_DIR_VER,
};
STYLE(s_page, FILL(0xF3EDE1, 0));
STYLE(s_sky, FILL(0x17335A, 0), LV_STYLE_CONST_BG_GRAD(&DUSK));
STYLE(s_card, FILL(0xFFFFFF, 12));
STYLE(s_name, WORDS(hearth_label_14, 0x5D6A70, LV_TEXT_ALIGN_LEFT));
STYLE(s_range, WORDS(hearth_label_14, 0x5D6A70, LV_TEXT_ALIGN_RIGHT));
STYLE(s_value, WORDS(hearth_title_22, 0x20323B, LV_TEXT_ALIGN_LEFT));
STYLE(s_axis, WORDS(hearth_caption_12, 0x7B868A, LV_TEXT_ALIGN_CENTER), LV_STYLE_CONST_TEXT_LINE_SPACE(5));
STYLE(s_soft, WORDS(hearth_label_14, 0xE8EDF6, LV_TEXT_ALIGN_CENTER));
STYLE(s_target, WORDS(hearth_numeral_44, 0xFFFFFF, LV_TEXT_ALIGN_CENTER));
STYLE(s_ring, RING(0x3A5580));
STYLE(s_ring_on, RING(0xFF9A4A));
STYLE(s_ring_knob, FILL(0xF4EFE9, LV_RADIUS_CIRCLE));
STYLE(s_grid, LV_STYLE_CONST_LINE_COLOR(RGB(0xE8E2D6)), LV_STYLE_CONST_LINE_WIDTH(1),
      LV_STYLE_CONST_PAD_BOTTOM(1));   /* else the lowest line falls outside */
STYLE(s_curve, LV_STYLE_CONST_LINE_WIDTH(3), LV_STYLE_CONST_LINE_ROUNDED(true));
STYLE(s_no_point, LV_STYLE_CONST_WIDTH(0), LV_STYLE_CONST_HEIGHT(0));
STYLE(s_now, FILL(0xFFFFFF, LV_RADIUS_CIRCLE), LV_STYLE_CONST_WIDTH(12), LV_STYLE_CONST_HEIGHT(12),
      LV_STYLE_CONST_BORDER_COLOR(RGB(0xE2703A)), LV_STYLE_CONST_BORDER_WIDTH(3));
STYLE(s_track, FILL(0xCFD4D2, LV_RADIUS_CIRCLE));
STYLE(s_track_on, LV_STYLE_CONST_BG_COLOR(RGB(0xFF9A4A)));
STYLE(s_knob, FILL(0xFFFFFF, LV_RADIUS_CIRCLE), LV_STYLE_CONST_PAD_TOP(-3), LV_STYLE_CONST_PAD_BOTTOM(-3), LV_STYLE_CONST_PAD_LEFT(-3),
      LV_STYLE_CONST_PAD_RIGHT(-3));
STYLE(s_modes, FILL(0xE2DACB, 14), LV_STYLE_CONST_PAD_TOP(4), LV_STYLE_CONST_PAD_BOTTOM(4), LV_STYLE_CONST_PAD_LEFT(4), LV_STYLE_CONST_PAD_RIGHT(4),
      LV_STYLE_CONST_PAD_COLUMN(4));
STYLE(s_mode, WORDS(hearth_label_14, 0x4A575C, LV_TEXT_ALIGN_CENTER));
STYLE(s_mode_on, FILL(0x20323B, 11), LV_STYLE_CONST_TEXT_COLOR(RGB(0xFFFFFF)));

/* ------------------------------------------------------------ parts */

static lv_obj_t *box(lv_obj_t *parent, const lv_style_t *style, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    if (style) lv_obj_add_style(object, style, 0);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, w, h);
    return object;
}

/* `w` 0: as wide as its text. A label that changes has a fixed size, so its new text lays nothing out again. */
static lv_obj_t *label(lv_obj_t *parent, const lv_style_t *style, const char *text, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *made = lv_label_create(parent);
    lv_obj_add_style(made, style, 0);
    lv_obj_set_pos(made, x, y);
    if (w) lv_obj_set_size(made, w, h);
    if (text) lv_label_set_text_static(made, text);
    return made;
}

/* A label that follows a temperature in tenths of a degree; the user data is its format. */
static void show_tenths(lv_observer_t *observer, lv_subject_t *subject)
{
    int32_t tenths = lv_subject_get_int(subject);
    lv_label_set_text_fmt(lv_observer_get_target_obj(observer), lv_observer_get_user_data(observer), (int) (tenths / 10), (int) (tenths % 10));
}

static void show_target(lv_observer_t *observer, lv_subject_t *subject)
{
    int32_t halves = lv_subject_get_int(subject);
    lv_label_set_text_fmt(lv_observer_get_target_obj(observer), "%d.%d°", (int) (halves / 2), halves % 2 ? 5 : 0);
}

/* ------------------------------------------------------------ landscape */

static void draw_scene(lv_event_t *event)
{
    lv_area_t home;
    lv_obj_get_coords(lv_event_get_target_obj(event), &home);
    climate_draw_shapes(lv_event_get_layer(event), &home, SCENE, sizeof SCENE / sizeof SCENE[0], LV_OPA_COVER);
}

/* It smokes while the room is colder than the target. */
static void smoke_follows(lv_observer_t *observer, lv_subject_t *subject)
{
    LV_UNUSED(subject);
    lv_obj_t *smoke = lv_observer_get_target_obj(observer);
    bool heating = lv_subject_get_int(&climate_now) < lv_subject_get_int(&climate_target) * 5;
    if (heating != lv_obj_has_flag(smoke, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_set_flag(smoke, LV_OBJ_FLAG_HIDDEN, !heating);
    climate_smoke_run(smoke, heating);
}

static void make_landscape(lv_obj_t *screen)
{
    lv_obj_t *sky = box(screen, &s_sky, 0, 0, 204, 320);
    lv_obj_add_event_cb(sky, draw_scene, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_t *smoke = box(sky, NULL, 129, 167, 22, 53);
    lv_obj_add_flag(smoke, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(smoke, climate_smoke_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_subject_add_observer_obj(&climate_now, smoke_follows, smoke, NULL);
    lv_subject_add_observer_obj(&climate_target, smoke_follows, smoke, NULL);
}

/* ------------------------------------------------------------ dial, day, rooms, modes */

static void make_dial(lv_obj_t *screen)
{
    lv_obj_t *arc = lv_arc_create(screen);
    lv_obj_add_style(arc, &s_ring, LV_PART_MAIN);
    lv_obj_add_style(arc, &s_ring_on, LV_PART_INDICATOR);
    lv_obj_add_style(arc, &s_ring_knob, LV_PART_KNOB);
    lv_obj_set_pos(arc, 10, 12);
    lv_obj_set_size(arc, 184, 184);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, 32, 52);   /* half degrees: 16 to 26 */
    lv_arc_bind_value(arc, &climate_target);
    label(screen, &s_soft, "Target", 42, 46, 120, 16);
    lv_subject_add_observer_obj(&climate_target, show_target, label(screen, &s_target, NULL, 44, 69, 116, 46), NULL);
    lv_subject_add_observer_obj(&climate_now, show_tenths, label(screen, &s_soft, NULL, 62, 122, 80, 16), "now %d.%d°");
}

static void make_day(lv_obj_t *screen)
{
    lv_obj_t *card = box(screen, &s_card, 212, 8, 260, 114);
    label(card, &s_name, "Living room today", 10, 8, 0, 0);
    int32_t low = climate_day[0], high = low;
    for (int hour = 1; hour < CLIMATE_HOURS; hour++) {
        low = LV_MIN(low, climate_day[hour]);
        high = LV_MAX(high, climate_day[hour]);
    }
    lv_obj_t *range = label(card, &s_range, NULL, 150, 8, 100, 16);
    lv_label_set_text_fmt(range, "%d.%d° to %d.%d°", (int) (low / 10), (int) (low % 10), (int) (high / 10), (int) (high % 10));

    lv_obj_t *chart = lv_chart_create(card);
    lv_obj_add_style(chart, &s_grid, LV_PART_MAIN);
    lv_obj_add_style(chart, &s_curve, LV_PART_ITEMS);
    lv_obj_add_style(chart, &s_no_point, LV_PART_INDICATOR);
    lv_obj_add_style(chart, &s_now, LV_PART_CURSOR);
    lv_obj_remove_flag(chart, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(chart, 30, 34);
    lv_obj_set_size(chart, 220, 61);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, 25);
    lv_chart_set_axis_range(chart, LV_CHART_AXIS_PRIMARY_Y, 160, 220);
    lv_chart_set_div_line_count(chart, 4, 0);
    lv_chart_series_t *curve = lv_chart_add_series(chart, lv_color_hex(0xE2703A), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_series_ext_y_array(chart, curve, climate_day);   /* read where it is, not copied */
    lv_chart_cursor_t *now = lv_chart_add_cursor(chart, lv_color_white(), LV_DIR_LEFT);   /* a cursor of no direction has no dot either */
    lv_chart_set_cursor_point(chart, now, curve, CLIMATE_HOURS - 1);

    label(card, &s_axis, "22\n20\n18\n16", 8, 28, 0, 0);
    static const char *const hours[] = {"0", "6", "12", "18", "24"};
    static const uint8_t left[] = {24, 75, 130, 185, 235};
    for (int index = 0; index < 5; index++) label(card, &s_axis, hours[index], left[index], 98, 20, 15);
}

static void make_room(lv_obj_t *screen, climate_room_t *room, int32_t x, int32_t y)
{
    lv_obj_t *card = box(screen, &s_card, x, y, 126, 60);
    label(card, &s_name, room->name, 10, 7, 0, 0);
    lv_subject_add_observer_obj(&room->tenths, show_tenths, label(card, &s_value, NULL, 10, 26, 66, 26), "%d.%d°");
    lv_obj_t *heat = lv_switch_create(card);
    lv_obj_add_style(heat, &s_track, LV_PART_MAIN);
    lv_obj_add_style(heat, &s_track_on, LV_PART_MAIN | LV_STATE_CHECKED);
    lv_obj_add_style(heat, &s_knob, LV_PART_KNOB);
    lv_obj_set_pos(heat, 78, 28);
    lv_obj_set_size(heat, 40, 24);
    lv_obj_set_ext_click_area(heat, 8);
    lv_obj_bind_checked(heat, &room->heat);
}

static void make_modes(lv_obj_t *screen)
{
    static const char *const names[] = {"Day", "Eco", "Night", "Away", ""};
    lv_obj_t *matrix = lv_buttonmatrix_create(screen);
    lv_obj_add_style(matrix, &s_modes, LV_PART_MAIN);
    lv_obj_add_style(matrix, &s_mode, LV_PART_ITEMS);
    lv_obj_add_style(matrix, &s_mode_on, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_pos(matrix, 212, 260);
    lv_obj_set_size(matrix, 260, 52);
    lv_buttonmatrix_set_map(matrix, names);
    lv_buttonmatrix_set_button_ctrl_all(matrix, LV_BUTTONMATRIX_CTRL_CLICK_TRIG);
    lv_obj_add_event_cb(matrix, climate_mode_pressed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_subject_add_observer_obj(&climate_mode, climate_show_mode, matrix, NULL);
}

lv_obj_t *climate_screen(void)
{
    lv_obj_t *screen = lv_obj_create(NULL);
    lv_obj_add_style(screen, &s_page, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    make_landscape(screen);
    make_dial(screen);
    make_day(screen);
    for (int index = 0; index < CLIMATE_ROOMS; index++) make_room(screen, &climate_rooms[index], index % 2 ? 346 : 212, index / 2 ? 194 : 128);
    make_modes(screen);
    return screen;
}
