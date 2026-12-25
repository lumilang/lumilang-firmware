/*
 * The stock arm's widget screens (widget_screens.h): the same screens as widgets_lumilang.c, written as a hand-written LVGL screen
 * is, with LVGL's own widget classes lv_arc, lv_bar, lv_slider, lv_button and lv_label, which the panel's LVGL does not link
 * and the host's reference LVGL (plugin/host/harness.py, SCALE_REFERENCE) does. A value change is the widget's setter, and
 * touch is the pointer indev (touch_pointer.c) reaching the widgets through LVGL's own input path. @req CAP-3
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "cmp_arm.h"
#include "touch_pointer.h"
#include "lumilang_fonts.h"
#include "widget_screens.h"
#include "lumilang_icons.h"
#include "icons_compiled.h"

#define WIDGET_MAX 12   /* the most values any scenario drives: a bar stack of 12, a page of 12 rows */
#define SCROLL_LANE 15  /* the 2.5 mm lane LumiLang adds to a scrolling column's right padding, in pixels */

void ground(lv_obj_t *screen);   /* arm_raw.c's screen look */

static cmp_screen_t s_screen;
static int s_count, s_nodes;
static lv_obj_t *s_value[WIDGET_MAX], *s_reading[WIDGET_MAX];
static lv_obj_t *s_list;   /* a long list's scroller */

static lv_color_t colour(uint32_t hex) { return lv_color_hex(hex); }

/* A plain object that only lays its children out. */
static lv_obj_t *container(lv_obj_t *parent, int32_t width, int32_t height)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(object, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(object, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(object, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(object, 0, LV_PART_MAIN);
    lv_obj_set_size(object, width, height);
    s_nodes++;
    return object;
}

static lv_obj_t *column(lv_obj_t *parent, int32_t gap)
{
    lv_obj_t *object = container(parent, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(object, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(object, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(object, gap, LV_PART_MAIN);
    return object;
}

static lv_obj_t *text(lv_obj_t *parent, const char *words, const lv_font_t *font, uint32_t hex)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(label, colour(hex), LV_PART_MAIN);
    lv_label_set_text(label, words);
    s_nodes++;
    return label;
}

/* The track and the value's fill of a bar or a slider, as a class gives them in the document. */
static void track_look(lv_obj_t *object)
{
    lv_obj_set_style_bg_color(object, colour(WIDGET_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(object, 6, LV_PART_MAIN);
    lv_obj_set_style_bg_color(object, colour(WIDGET_LIT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(object, 6, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(object, 0, LV_PART_MAIN);
}

static lv_obj_t *bar_make(lv_obj_t *parent, int32_t width, int32_t height, int value)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_size(bar, width, height);
    track_look(bar);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, value, LV_ANIM_OFF);
    s_nodes++;
    return bar;
}

static void slider_moved(lv_event_t *event)
{
    lv_obj_t *reading = lv_event_get_user_data(event);
    if (reading) lv_label_set_text_fmt(reading, "%d", (int) lv_slider_get_value(lv_event_get_target_obj(event)));
}

/* A slider that writes `reading` as it moves, as the document's bound key does for its label. */
static lv_obj_t *slider_make(lv_obj_t *parent, int32_t width, int32_t height, int value, lv_obj_t *reading)
{
    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_set_size(slider, width, height);
    track_look(slider);
    lv_obj_set_style_bg_color(slider, colour(WIDGET_TEXT), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 7, LV_PART_KNOB);   /* the knob LumiLang draws, 34 px across on a 20 px track */
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_add_event_cb(slider, slider_moved, LV_EVENT_VALUE_CHANGED, reading);
    s_nodes++;
    return slider;
}

static lv_obj_t *arc_make(lv_obj_t *parent, int32_t diameter, int32_t stroke, int value)
{
    lv_obj_t *arc = lv_arc_create(parent);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(arc, diameter, diameter);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, stroke, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, colour(WIDGET_TRACK), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, stroke, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, colour(WIDGET_LIT), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_KNOB);
    lv_arc_set_bg_angles(arc, ARC_FROM, ARC_TO);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, value);
    s_nodes++;
    return arc;
}

/* A key: a button with its label centred, pressed look a colour step. */
static void key_make(lv_obj_t *parent, int32_t width, int32_t height, int digit)
{
    lv_obj_t *key = lv_button_create(parent);
    lv_obj_set_size(key, width, height);
    lv_obj_set_style_bg_color(key, colour(WIDGET_KEY), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(key, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(key, colour(WIDGET_KEY_HELD), LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(key, colour(WIDGET_KEY_LINE), LV_PART_MAIN);
    lv_obj_set_style_border_width(key, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(key, 6, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(key, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(key, 0, LV_PART_MAIN);
    char digits[4];
    snprintf(digits, sizeof digits, "%d", digit % 10);
    lv_obj_center(text(key, digits, &hearth_title_22, WIDGET_TEXT));
    s_nodes++;
}

static void build_arcs(lv_obj_t *screen)
{
    for (int index = 0; index < s_count; index++) {
        s_value[index] = arc_make(screen, arc_diameter(s_count, index), arc_width(s_count), widget_value(index, 0));
        lv_obj_center(s_value[index]);
    }
}

static void build_bars(lv_obj_t *screen)
{
    lv_obj_t *stack = column(screen, BAR_PITCH - BAR_HEIGHT);
    for (int index = 0; index < s_count; index++) s_value[index] = bar_make(stack, BAR_WIDTH, BAR_HEIGHT, widget_value(index, 0));
}

static void build_slider(lv_obj_t *screen)
{
    lv_obj_t *stack = column(screen, 16);
    lv_obj_t *reading = text(stack, "", &hearth_title_22, WIDGET_TEXT);
    lv_label_set_text_fmt(reading, "%d", widget_value(0, 0));
    s_value[0] = slider_make(stack, SLIDER_WIDTH, SLIDER_HEIGHT, widget_value(0, 0), reading);
    s_reading[0] = reading;
}

static void build_buttons(lv_obj_t *screen)
{
    lv_obj_t *grid = container(screen, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_all(grid, KEY_GAP, LV_PART_MAIN);
    lv_obj_set_style_pad_column(grid, KEY_GAP, LV_PART_MAIN);
    lv_obj_set_style_pad_row(grid, KEY_GAP, LV_PART_MAIN);
    for (int index = 0; index < s_count; index++) key_make(grid, KEY_WIDTH, KEY_HEIGHT, index);
}

/* One row of the page by kind: a bar, a slider, an arc with its reading, or four keys. */
static void build_page_row(lv_obj_t *page, int index)
{
    lv_obj_t *row = container(page, lv_pct(100), PAGE_ROW_HEIGHT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 12, LV_PART_MAIN);
    char words[16];
    switch (index % PAGE_ROW_KINDS) {
    case PAGE_BAR_ROW:
        snprintf(words, sizeof words, "Level %d", index);
        lv_obj_set_width(text(row, words, &hearth_label_14, WIDGET_TEXT), 100);
        s_value[index] = bar_make(row, 300, 16, widget_value(index, 0));
        break;
    case PAGE_SLIDER_ROW:
        snprintf(words, sizeof words, "Gain %d", index);
        lv_obj_set_width(text(row, words, &hearth_label_14, WIDGET_TEXT), 100);
        s_value[index] = slider_make(row, 300, 16, widget_value(index, 0), NULL);
        break;
    case PAGE_ARC_ROW:
        s_value[index] = arc_make(row, 56, 8, widget_value(index, 0));
        snprintf(words, sizeof words, "%d", widget_value(index, 0));
        s_reading[index] = text(row, words, &hearth_label_14, WIDGET_TEXT);
        break;
    default:
        for (int key = 0; key < 4; key++) key_make(row, 98, 44, key);
    }
}

static void build_page(lv_obj_t *screen)
{
    lv_obj_t *page = container(screen, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(page, PAGE_PADDING, LV_PART_MAIN);
    lv_obj_set_style_pad_right(page, PAGE_PADDING + (s_screen == SCREEN_MIXED ? 0 : SCROLL_LANE), LV_PART_MAIN);
    lv_obj_set_style_pad_row(page, PAGE_GAP, LV_PART_MAIN);
    if (s_screen != SCREEN_MIXED) {
        lv_obj_add_flag(page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);   /* a press on its padding must find it */
        lv_obj_set_scroll_dir(page, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_set_style_bg_color(page, colour(WIDGET_TRACK), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(page, LV_OPA_70, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(page, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
        lv_obj_set_style_width(page, 9, LV_PART_SCROLLBAR);
    }
    if (s_screen == SCREEN_PAGE_SNAP) lv_obj_set_scroll_snap_y(page, LV_SCROLL_SNAP_START);
    for (int index = 0; index < s_count; index++) build_page_row(page, index);
}


/* ------------------------------------------------------------ long lists */

/* The rows' looks, made once outside every region as a skilled author shares them, never a local style per row. */
static lv_style_t s_row_style, s_rich_style, s_text_style, s_title_style, s_muted_style, s_column_style, s_icon_style,
                  s_toggle_style, s_toggle_on_style, s_knob_style, s_knob_on_style, s_cell_style;
static const lv_image_dsc_t *s_icon;

static void list_styles(void)
{
    static bool made;
    if (made) return;
    made = true;
    lv_style_init(&s_row_style);
    lv_style_set_bg_color(&s_row_style, colour(WIDGET_KEY));
    lv_style_set_bg_opa(&s_row_style, LV_OPA_COVER);
    lv_style_set_radius(&s_row_style, 0);
    lv_style_set_border_width(&s_row_style, 0);
    lv_style_set_pad_ver(&s_row_style, 0);
    lv_style_set_pad_hor(&s_row_style, LIST_INSET);
    lv_style_set_pad_column(&s_row_style, LIST_RICH_GAP);
    lv_style_set_flex_cross_place(&s_row_style, LV_FLEX_ALIGN_CENTER);
    lv_style_set_flex_track_place(&s_row_style, LV_FLEX_ALIGN_CENTER);
    lv_style_set_height(&s_row_style, LIST_TEXT_HEIGHT);
    lv_style_set_text_color(&s_row_style, colour(WIDGET_TEXT));
    lv_style_set_text_font(&s_row_style, &hearth_body_17);
    lv_style_init(&s_rich_style);
    lv_style_set_height(&s_rich_style, LIST_RICH_HEIGHT);
    lv_style_init(&s_text_style);
    lv_style_set_text_color(&s_text_style, colour(WIDGET_TEXT));
    lv_style_set_text_font(&s_text_style, &hearth_body_17);
    lv_style_init(&s_title_style);
    lv_style_set_text_color(&s_title_style, colour(WIDGET_TEXT));
    lv_style_set_text_font(&s_title_style, &hearth_body_17);
    lv_style_init(&s_muted_style);
    lv_style_set_text_color(&s_muted_style, colour(LIST_MUTED));
    lv_style_set_text_font(&s_muted_style, &hearth_label_14);
    lv_style_init(&s_column_style);
    lv_style_set_bg_opa(&s_column_style, LV_OPA_TRANSP);
    lv_style_set_border_width(&s_column_style, 0);
    lv_style_set_pad_all(&s_column_style, 0);
    lv_style_set_pad_row(&s_column_style, 0);
    lv_style_set_width(&s_column_style, 1);
    lv_style_set_height(&s_column_style, LV_SIZE_CONTENT);
    lv_style_set_flex_grow(&s_column_style, 1);
    lv_style_set_layout(&s_column_style, LV_LAYOUT_FLEX);
    lv_style_set_flex_flow(&s_column_style, LV_FLEX_FLOW_COLUMN);
    lv_style_init(&s_icon_style);
    lv_style_set_image_recolor(&s_icon_style, colour(WIDGET_LIT));
    lv_style_set_image_recolor_opa(&s_icon_style, LV_OPA_COVER);
    lv_style_init(&s_toggle_style);
    lv_style_set_width(&s_toggle_style, LIST_TOGGLE_WIDTH);
    lv_style_set_height(&s_toggle_style, LIST_TOGGLE_HEIGHT);
    lv_style_set_radius(&s_toggle_style, LV_RADIUS_CIRCLE);
    lv_style_set_bg_color(&s_toggle_style, colour(WIDGET_TRACK));
    lv_style_set_bg_opa(&s_toggle_style, LV_OPA_COVER);
    lv_style_init(&s_toggle_on_style);
    lv_style_set_bg_color(&s_toggle_on_style, colour(WIDGET_LIT));
    lv_style_set_bg_opa(&s_toggle_on_style, LV_OPA_COVER);
    lv_style_set_radius(&s_toggle_on_style, LV_RADIUS_CIRCLE);
    lv_style_init(&s_knob_style);
    lv_style_set_bg_color(&s_knob_style, colour(LIST_MUTED));
    lv_style_set_bg_opa(&s_knob_style, LV_OPA_COVER);
    lv_style_set_radius(&s_knob_style, LV_RADIUS_CIRCLE);
    lv_style_set_pad_all(&s_knob_style, -4);
    lv_style_init(&s_knob_on_style);
    lv_style_set_bg_color(&s_knob_on_style, colour(LIST_ON_KNOB));
    lv_style_init(&s_cell_style);
    lv_style_set_bg_color(&s_cell_style, colour(WIDGET_KEY));
    lv_style_set_bg_opa(&s_cell_style, LV_OPA_COVER);
    lv_style_set_text_color(&s_cell_style, colour(WIDGET_TEXT));
    lv_style_set_text_font(&s_cell_style, &hearth_body_17);
    lv_style_set_pad_left(&s_cell_style, LIST_INSET);
    lv_style_set_pad_right(&s_cell_style, LIST_INSET);
    lv_style_set_border_side(&s_cell_style, LV_BORDER_SIDE_BOTTOM);
    lv_style_set_border_width(&s_cell_style, 2 * LIST_GAP);   /* the table lets the next cell cover half of it */
    lv_style_set_border_color(&s_cell_style, colour(LIST_GROUND));
    lv_style_set_radius(&s_cell_style, 0);
    lumilang_icon_t held;
    s_icon = icons_compiled.get("mdi:lightbulb", 13, &held);
}

/* The scroller both list kinds share: the whole screen, the 2.5 mm lane LumiLang keeps for its scrollbar, the bar styled as the page's. */
static void scroller_look(lv_obj_t *scroller)
{
    lv_obj_set_size(scroller, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(scroller, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(scroller, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(scroller, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scroller, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_right(scroller, SCROLL_LANE, LV_PART_MAIN);
    lv_obj_set_scroll_dir(scroller, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroller, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(scroller, colour(WIDGET_TRACK), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_70, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(scroller, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(scroller, 9, LV_PART_SCROLLBAR);
}

/* Every row an object, through LVGL's own list: lv_list_add_button() makes the row, its icon and its text. */
static void build_list(lv_obj_t *screen, bool rich)
{
    s_list = lv_list_create(screen);
    scroller_look(s_list);
    lv_obj_set_style_pad_row(s_list, LIST_GAP, LV_PART_MAIN);
    char words[24];
    for (int index = 0; index < s_count; index++) {
        snprintf(words, sizeof words, rich ? "Room %d" : "Item %d", index);
        lv_obj_t *row = lv_list_add_button(s_list, rich ? s_icon : NULL, rich ? NULL : words);
        lv_obj_add_style(row, &s_row_style, LV_PART_MAIN);
        s_nodes += 2;
        if (!rich) {
            lv_obj_add_style(lv_obj_get_child(row, 0), &s_text_style, LV_PART_MAIN);
            continue;
        }
        lv_obj_add_style(row, &s_rich_style, LV_PART_MAIN);
        lv_obj_add_style(lv_obj_get_child(row, 0), &s_icon_style, LV_PART_MAIN);
        lv_obj_t *column = lv_obj_create(row);
        lv_obj_remove_flag(column, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_style(column, &s_column_style, LV_PART_MAIN);
        lv_obj_t *title = lv_label_create(column);
        lv_obj_add_style(title, &s_title_style, LV_PART_MAIN);
        lv_label_set_text(title, words);
        lv_obj_t *subtitle = lv_label_create(column);
        lv_obj_add_style(subtitle, &s_muted_style, LV_PART_MAIN);
        lv_label_set_text_fmt(subtitle, "Sensor %d", index);
        lv_obj_t *toggle = lv_switch_create(row);
        lv_obj_add_style(toggle, &s_toggle_style, LV_PART_MAIN);
        lv_obj_add_style(toggle, &s_toggle_on_style, LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_add_style(toggle, &s_knob_style, LV_PART_KNOB);
        lv_obj_add_style(toggle, &s_knob_on_style, LV_PART_KNOB | LV_STATE_CHECKED);
        if (index % 2) lv_obj_add_state(toggle, LV_STATE_CHECKED);
        s_nodes += 4;
    }
}

/* The text rows as LVGL's table, which draws its cells without an object each; its row height is the font's plus padding. */
static void build_table(lv_obj_t *screen)
{
    s_list = lv_table_create(screen);
    scroller_look(s_list);
    lv_obj_add_style(s_list, &s_cell_style, LV_PART_ITEMS);
    int32_t text = lv_font_get_line_height(&hearth_body_17);
    int32_t above = (LIST_TEXT_HEIGHT - text) / 2;   /* sizes the row; the table centres its text in the row, gap included: 1 px lower */
    lv_obj_set_style_pad_top(s_list, above, LV_PART_ITEMS);
    lv_obj_set_style_pad_bottom(s_list, LIST_TEXT_HEIGHT - text - above + LIST_GAP, LV_PART_ITEMS);
    lv_table_set_column_count(s_list, 1);
    lv_table_set_row_count(s_list, (uint32_t) s_count);
    lv_table_set_column_width(s_list, 0, lv_display_get_horizontal_resolution(NULL) - SCROLL_LANE);
    char words[24];
    for (int index = 0; index < s_count; index++) {
        snprintf(words, sizeof words, "Item %d", index);
        lv_table_set_cell_value(s_list, (uint32_t) index, 0, words);
    }
    s_nodes = 1;
}

void widgets_scroll_to(int px)
{
    if (!s_list) return;
    lv_obj_scroll_to_y(s_list, px, LV_ANIM_OFF);
    lv_obj_update_layout(s_list);
}

int widgets_scroll_offset(int *first)
{
    int offset = s_list ? (int) lv_obj_get_scroll_y(s_list) : 0;
    int pitch = (s_screen == SCREEN_LIST_RICH ? LIST_RICH_HEIGHT : LIST_TEXT_HEIGHT) + LIST_GAP;
    if (first) *first = offset / pitch;
    return offset;
}

void widgets_prepare(cmp_screen_t screen, int count)
{
    if (screen >= SCREEN_LIST_TEXT) list_styles();
    else if (screen != SCREEN_BUTTONS && count > WIDGET_MAX) {
        fprintf(stderr, "lvglcmp: the native widget screens hold at most %d values\n", WIDGET_MAX);
        exit(2);
    }
    s_screen = screen;
    s_count = count;
}

void widgets_build(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *screen = lv_obj_create(NULL);
    ground(screen);
    s_nodes = 0;
    memset(s_value, 0, sizeof s_value);
    memset(s_reading, 0, sizeof s_reading);
    s_list = NULL;
    switch (s_screen) {
    case SCREEN_ARC:     build_arcs(screen); break;
    case SCREEN_BAR:     build_bars(screen); break;
    case SCREEN_SLIDER:  build_slider(screen); break;
    case SCREEN_BUTTONS: build_buttons(screen); break;
    case SCREEN_LIST_TEXT: build_list(screen, false); break;
    case SCREEN_LIST_RICH: build_list(screen, true); break;
    case SCREEN_TABLE_TEXT: build_table(screen); break;
    default:             build_page(screen); break;
    }
    lv_screen_load(screen);
    if (old && old != screen) lv_obj_delete(old);
    lv_obj_update_layout(screen);   /* inside the region, as lumilang_load() lays out inside its */
}

void widgets_update(int step)
{
    for (int index = 0; index < (s_screen == SCREEN_BUTTONS || s_screen >= SCREEN_LIST_TEXT ? 0 : s_count); index++) {
        lv_obj_t *value = s_value[index];
        int shown = widget_value(index, step);
        if (!value) continue;
        if (lv_obj_check_type(value, &lv_arc_class)) lv_arc_set_value(value, shown);
        else if (lv_obj_check_type(value, &lv_bar_class)) lv_bar_set_value(value, shown, LV_ANIM_OFF);
        else lv_slider_set_value(value, shown, LV_ANIM_OFF);
        if (s_reading[index]) lv_label_set_text_fmt(s_reading[index], "%d", shown);
    }
}

void widgets_teardown(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *blank = lv_obj_create(NULL);
    lv_screen_load(blank);
    if (old && old != blank) lv_obj_delete(old);
    for (int index = 0; index < WIDGET_MAX; index++) s_value[index] = s_reading[index] = NULL;
    s_list = NULL;
}

const char *widgets_document(void) { return NULL; }

int widgets_nodes(void) { return s_nodes; }

void arm_touch_open(void) { touch_pointer_open(NULL); }
