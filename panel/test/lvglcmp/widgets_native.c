/*
 * The LVGL arm's widget screens (widget_screens.h): the same screens as widgets_lumilang.c, written as an LVGL developer writes
 * them, with LVGL's own widgets (which the panel's LVGL does not link and the host's reference LVGL does). LVGL is built without
 * a theme, so no setter undoes one; a look is one shared style, never a local style per object; a key and a row are one lv_label
 * that carries its own background. Built again with CMP_OWN=1 (the `own` arm), keys that stand in a grid or a row are one
 * lv_buttonmatrix. A value change is the widget's setter, and touch is the pointer indev (touch_pointer.c) reaching the widgets
 * through LVGL's own input path. @req CAP-3 MEA-25
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "cmp_arm.h"
#include "ground.h"
#include "touch_pointer.h"
#include "lumilang_fonts.h"
#include "widget_screens.h"
#include "lumilang_icons.h"
#include "icons_compiled.h"

#ifndef CMP_OWN
#define CMP_OWN 0
#endif

#define WIDGET_MAX 12   /* the most values any scenario drives: a bar stack of 12, a page of 12 rows */
#define SCROLL_LANE 15  /* the 2.5 mm lane LumiLang adds to a scrolling column's right padding, in pixels */

static cmp_screen_t s_screen;
static int s_count, s_nodes;
static lv_obj_t *s_value[WIDGET_MAX], *s_reading[WIDGET_MAX];
static lv_obj_t *s_list;   /* a long list's scroller */

static lv_color_t colour(uint32_t hex) { return lv_color_hex(hex); }

/* ------------------------------------------------------------ the styles */

/* Made once, outside every measured region, and shared by every object of a kind. */
static lv_style_t s_title, s_note, s_stack, s_grid, s_page, s_page_row, s_track, s_fill, s_knob, s_arc_track, s_arc_fill,
                  s_key, s_key_held, s_bar_of_scroll;
static const lv_image_dsc_t *s_icon;

static void look_styles(void)
{
    lv_style_init(&s_title);
    lv_style_set_text_font(&s_title, &hearth_title_22);
    lv_style_init(&s_note);
    lv_style_set_text_font(&s_note, &hearth_label_14);
    lv_style_init(&s_track);
    lv_style_set_bg_color(&s_track, colour(WIDGET_TRACK));
    lv_style_set_bg_opa(&s_track, LV_OPA_COVER);
    lv_style_set_radius(&s_track, 6);
    lv_style_init(&s_fill);
    lv_style_set_bg_color(&s_fill, colour(WIDGET_LIT));
    lv_style_set_bg_opa(&s_fill, LV_OPA_COVER);
    lv_style_set_radius(&s_fill, 6);
    lv_style_init(&s_knob);
    lv_style_set_bg_color(&s_knob, colour(WIDGET_TEXT));
    lv_style_set_bg_opa(&s_knob, LV_OPA_COVER);
    lv_style_set_radius(&s_knob, LV_RADIUS_CIRCLE);
    lv_style_set_pad_all(&s_knob, 7);   /* the knob LumiLang draws, 34 px across on a 20 px track */
    int width = s_screen == SCREEN_ARC ? arc_width(s_count) : 8;
    lv_style_init(&s_arc_track);
    lv_style_set_arc_width(&s_arc_track, width);
    lv_style_set_arc_color(&s_arc_track, colour(WIDGET_TRACK));
    lv_style_set_arc_rounded(&s_arc_track, true);
    lv_style_init(&s_arc_fill);
    lv_style_set_arc_width(&s_arc_fill, width);
    lv_style_set_arc_color(&s_arc_fill, colour(WIDGET_LIT));
    lv_style_set_arc_rounded(&s_arc_fill, true);
}

static void layout_styles(void)
{
    lv_style_init(&s_stack);
    lv_style_set_size(&s_stack, lv_pct(100), lv_pct(100));
    lv_style_set_layout(&s_stack, LV_LAYOUT_FLEX);
    lv_style_set_flex_flow(&s_stack, LV_FLEX_FLOW_COLUMN);
    lv_style_set_flex_main_place(&s_stack, LV_FLEX_ALIGN_CENTER);
    lv_style_set_flex_cross_place(&s_stack, LV_FLEX_ALIGN_CENTER);
    lv_style_set_flex_track_place(&s_stack, LV_FLEX_ALIGN_CENTER);
    lv_style_set_pad_row(&s_stack, s_screen == SCREEN_BAR ? BAR_PITCH - BAR_HEIGHT : 16);
    lv_style_init(&s_grid);
    lv_style_set_size(&s_grid, lv_pct(100), lv_pct(100));
    lv_style_set_layout(&s_grid, LV_LAYOUT_FLEX);
    lv_style_set_flex_flow(&s_grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_style_set_pad_all(&s_grid, KEY_GAP);
    lv_style_set_pad_column(&s_grid, KEY_GAP);
    lv_style_set_pad_row(&s_grid, KEY_GAP);
    lv_style_init(&s_page);
    lv_style_set_size(&s_page, lv_pct(100), lv_pct(100));
    lv_style_set_layout(&s_page, LV_LAYOUT_FLEX);
    lv_style_set_flex_flow(&s_page, LV_FLEX_FLOW_COLUMN);
    lv_style_set_pad_all(&s_page, PAGE_PADDING);
    lv_style_set_pad_right(&s_page, PAGE_PADDING + (s_screen == SCREEN_MIXED ? 0 : SCROLL_LANE));
    lv_style_set_pad_row(&s_page, PAGE_GAP);
    lv_style_init(&s_page_row);
    lv_style_set_size(&s_page_row, lv_pct(100), PAGE_ROW_HEIGHT);
    lv_style_set_layout(&s_page_row, LV_LAYOUT_FLEX);
    lv_style_set_flex_flow(&s_page_row, LV_FLEX_FLOW_ROW);
    lv_style_set_flex_cross_place(&s_page_row, LV_FLEX_ALIGN_CENTER);
    lv_style_set_flex_track_place(&s_page_row, LV_FLEX_ALIGN_CENTER);
    lv_style_set_pad_column(&s_page_row, 12);
    lv_style_init(&s_bar_of_scroll);
    lv_style_set_bg_color(&s_bar_of_scroll, colour(WIDGET_TRACK));
    lv_style_set_bg_opa(&s_bar_of_scroll, LV_OPA_70);
    lv_style_set_radius(&s_bar_of_scroll, LV_RADIUS_CIRCLE);
    lv_style_set_width(&s_bar_of_scroll, 9);
}

/* A plain object that only lays its children out. */
static lv_obj_t *container(lv_obj_t *parent, lv_style_t *style)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(object, style, LV_PART_MAIN);
    s_nodes++;
    return object;
}

/* The screen's ground gives the text its font and colour. */
static lv_obj_t *text(lv_obj_t *parent, const char *words, lv_style_t *style)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_add_style(label, style, LV_PART_MAIN);
    lv_label_set_text(label, words);
    s_nodes++;
    return label;
}

static lv_obj_t *bar_make(lv_obj_t *parent, int32_t width, int32_t height, int value)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_size(bar, width, height);
    lv_obj_add_style(bar, &s_track, LV_PART_MAIN);
    lv_obj_add_style(bar, &s_fill, LV_PART_INDICATOR);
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
    lv_obj_add_style(slider, &s_track, LV_PART_MAIN);
    lv_obj_add_style(slider, &s_fill, LV_PART_INDICATOR);
    lv_obj_add_style(slider, &s_knob, LV_PART_KNOB);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    if (reading) lv_obj_add_event_cb(slider, slider_moved, LV_EVENT_VALUE_CHANGED, reading);
    s_nodes++;
    return slider;
}

static lv_obj_t *arc_make(lv_obj_t *parent, int32_t diameter, int value)
{
    lv_obj_t *arc = lv_arc_create(parent);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(arc, diameter, diameter);
    lv_obj_add_style(arc, &s_arc_track, LV_PART_MAIN);
    lv_obj_add_style(arc, &s_arc_fill, LV_PART_INDICATOR);
    lv_arc_set_bg_angles(arc, ARC_FROM, ARC_TO);
    lv_arc_set_value(arc, value);
    s_nodes++;
    return arc;
}

#if CMP_OWN
/* `count` keys as one lv_buttonmatrix, `across` to a row, with the keys' look. */
static void keys_make(lv_obj_t *parent, int count, int across, int32_t width, int32_t height, int32_t gap)
{
    static const char *const digits[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    static const char *map[2][64];
    const char **keys = map[count == 4];   /* the page's rows of four share one map, the grid has its own */
    int at = 0;
    for (int key = 0; key < count; key++) {
        if (key && key % across == 0) keys[at++] = "\n";
        keys[at++] = digits[key % 10];
    }
    keys[at] = "";
    lv_obj_t *matrix = lv_buttonmatrix_create(parent);
    lv_obj_set_size(matrix, across * width + (across - 1) * gap, (count / across) * (height + gap) - gap);
    lv_obj_set_style_pad_row(matrix, gap, LV_PART_MAIN);
    lv_obj_set_style_pad_column(matrix, gap, LV_PART_MAIN);
    lv_obj_add_style(matrix, &s_key, LV_PART_ITEMS);
    lv_obj_add_style(matrix, &s_key_held, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_buttonmatrix_set_map(matrix, keys);
    s_nodes++;
}
#else
/* `count` keys, each one lv_label that takes a tap; the parent lays them out. */
static void keys_make(lv_obj_t *parent, int count, int across, int32_t width, int32_t height, int32_t gap)
{
    (void) across; (void) width; (void) height; (void) gap;
    for (int key = 0; key < count; key++) {
        lv_obj_t *label = lv_label_create(parent);
        lv_obj_add_flag(label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(label, &s_key, LV_PART_MAIN);
        lv_obj_add_style(label, &s_key_held, LV_PART_MAIN | LV_STATE_PRESSED);
        lv_label_set_text_fmt(label, "%d", key % 10);
        s_nodes++;
    }
}
#endif

/* The key's look for one size; a screen has keys of one size. */
static void key_styles(int32_t width, int32_t height)
{
    card_look(&s_key, height, &hearth_title_22);
    lv_style_set_width(&s_key, width);
    lv_style_set_text_align(&s_key, LV_TEXT_ALIGN_CENTER);
    lv_style_init(&s_key_held);
    lv_style_set_bg_color(&s_key_held, colour(WIDGET_KEY_HELD));
}

static void build_arcs(lv_obj_t *screen)
{
    for (int index = 0; index < s_count; index++) {
        s_value[index] = arc_make(screen, arc_diameter(s_count, index), widget_value(index, 0));
        lv_obj_center(s_value[index]);
    }
}

static void build_bars(lv_obj_t *screen)
{
    lv_obj_t *stack = container(screen, &s_stack);
    for (int index = 0; index < s_count; index++) s_value[index] = bar_make(stack, BAR_WIDTH, BAR_HEIGHT, widget_value(index, 0));
}

static void build_slider(lv_obj_t *screen)
{
    lv_obj_t *stack = container(screen, &s_stack);
    lv_obj_t *reading = text(stack, "", &s_title);
    lv_label_set_text_fmt(reading, "%d", widget_value(0, 0));
    s_value[0] = slider_make(stack, SLIDER_WIDTH, SLIDER_HEIGHT, widget_value(0, 0), reading);
    s_reading[0] = reading;
}

static void build_buttons(lv_obj_t *screen)
{
    lv_obj_t *grid = container(screen, &s_grid);
    keys_make(grid, s_count, 4, KEY_WIDTH, KEY_HEIGHT, KEY_GAP);
}

/* One row of the page by kind: a bar, a slider, an arc with its reading, or four keys. */
static void build_page_row(lv_obj_t *page, int index)
{
    lv_obj_t *row = container(page, &s_page_row);
    char words[16];
    switch (index % PAGE_ROW_KINDS) {
    case PAGE_BAR_ROW:
        snprintf(words, sizeof words, "Level %d", index);
        lv_obj_set_width(text(row, words, &s_note), 100);
        s_value[index] = bar_make(row, 300, 16, widget_value(index, 0));
        break;
    case PAGE_SLIDER_ROW:
        snprintf(words, sizeof words, "Gain %d", index);
        lv_obj_set_width(text(row, words, &s_note), 100);
        s_value[index] = slider_make(row, 300, 16, widget_value(index, 0), NULL);
        break;
    case PAGE_ARC_ROW:
        s_value[index] = arc_make(row, 56, widget_value(index, 0));
        snprintf(words, sizeof words, "%d", widget_value(index, 0));
        s_reading[index] = text(row, words, &s_note);
        break;
    default:
        keys_make(row, 4, 4, 98, 44, 12);
    }
}

static void build_page(lv_obj_t *screen)
{
    lv_obj_t *page = container(screen, &s_page);
    if (s_screen != SCREEN_MIXED) {
        lv_obj_add_flag(page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);   /* a press on its padding must find it */
        lv_obj_set_scroll_dir(page, LV_DIR_VER);
        lv_obj_add_style(page, &s_bar_of_scroll, LV_PART_SCROLLBAR);
    }
    if (s_screen == SCREEN_PAGE_SNAP) lv_obj_set_scroll_snap_y(page, LV_SCROLL_SNAP_START);
    for (int index = 0; index < s_count; index++) build_page_row(page, index);
}

/* ------------------------------------------------------------ long lists */

/* The rows' looks, made once outside every region and shared. */
static lv_style_t s_row_style, s_rich_style, s_scroller_style, s_muted_style, s_icon_style, s_toggle_style, s_toggle_on_style,
                  s_knob_style, s_knob_on_style, s_cell_style;

static void list_styles(void)
{
    static bool made;
    if (made) return;
    made = true;
    int32_t line = lv_font_get_line_height(&hearth_body_17);
    lv_style_init(&s_row_style);
    lv_style_set_bg_color(&s_row_style, colour(WIDGET_KEY));
    lv_style_set_bg_opa(&s_row_style, LV_OPA_COVER);
    lv_style_set_width(&s_row_style, lv_pct(100));
    lv_style_set_height(&s_row_style, LIST_TEXT_HEIGHT);
    lv_style_set_pad_left(&s_row_style, LIST_INSET);
    lv_style_set_pad_top(&s_row_style, (LIST_TEXT_HEIGHT - line) / 2);
    lv_style_init(&s_rich_style);
    lv_style_set_bg_color(&s_rich_style, colour(WIDGET_KEY));
    lv_style_set_bg_opa(&s_rich_style, LV_OPA_COVER);
    lv_style_set_width(&s_rich_style, lv_pct(100));
    lv_style_set_height(&s_rich_style, LIST_RICH_HEIGHT);
    lv_style_init(&s_scroller_style);
    lv_style_set_size(&s_scroller_style, lv_pct(100), lv_pct(100));
    lv_style_set_pad_right(&s_scroller_style, SCROLL_LANE);
    lv_style_set_pad_row(&s_scroller_style, LIST_GAP);
    lv_style_init(&s_muted_style);
    lv_style_set_text_color(&s_muted_style, colour(LIST_MUTED));
    lv_style_set_text_font(&s_muted_style, &hearth_label_14);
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

/* Every row on the glass is an object: one lv_label for a text row; for a rich row a plain object holding an image, two
 * labels and an lv_switch at fixed places. LVGL has no list that reuses rows. */
static void build_list(lv_obj_t *screen, bool rich)
{
    s_list = lv_obj_create(screen);
    lv_obj_add_style(s_list, &s_scroller_style, LV_PART_MAIN);
    lv_obj_add_style(s_list, &s_bar_of_scroll, LV_PART_SCROLLBAR);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    int32_t top = (LIST_RICH_HEIGHT - lv_font_get_line_height(&hearth_body_17) - lv_font_get_line_height(&hearth_label_14)) / 2;
    int32_t after_icon = LIST_INSET + LIST_ICON + LIST_RICH_GAP;
    for (int index = 0; index < s_count; index++) {
        if (!rich) {
            lv_obj_t *row = lv_label_create(s_list);
            lv_obj_add_style(row, &s_row_style, LV_PART_MAIN);
            lv_label_set_text_fmt(row, "Item %d", index);
            s_nodes++;
            continue;
        }
        lv_obj_t *row = lv_obj_create(s_list);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_style(row, &s_rich_style, LV_PART_MAIN);
        lv_obj_t *icon = lv_image_create(row);
        lv_image_set_src(icon, s_icon);
        lv_obj_add_style(icon, &s_icon_style, LV_PART_MAIN);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, LIST_INSET, 0);
        lv_obj_t *title = lv_label_create(row);
        lv_label_set_text_fmt(title, "Room %d", index);
        lv_obj_set_pos(title, after_icon, top);
        lv_obj_t *subtitle = lv_label_create(row);
        lv_obj_add_style(subtitle, &s_muted_style, LV_PART_MAIN);
        lv_label_set_text_fmt(subtitle, "Sensor %d", index);
        lv_obj_set_pos(subtitle, after_icon, top + lv_font_get_line_height(&hearth_body_17));
        lv_obj_t *toggle = lv_switch_create(row);
        lv_obj_add_style(toggle, &s_toggle_style, LV_PART_MAIN);
        lv_obj_add_style(toggle, &s_toggle_on_style, LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_add_style(toggle, &s_knob_style, LV_PART_KNOB);
        lv_obj_add_style(toggle, &s_knob_on_style, LV_PART_KNOB | LV_STATE_CHECKED);
        lv_obj_align(toggle, LV_ALIGN_RIGHT_MID, -LIST_INSET, 0);
        if (index % 2) lv_obj_add_state(toggle, LV_STATE_CHECKED);
        s_nodes += 5;
    }
    /* A full pool hands out no more objects and, built as a product, says nothing: the list is then short, not small. */
    uint32_t made = lv_obj_get_child_count(s_list);
    if ((int) made < s_count || (rich && made && lv_obj_get_child_count(lv_obj_get_child(s_list, -1)) < 4))
        printf("@@REFUSED {\"why\":\"LVGL's pool is full\",\"rows\":%u}\n", (unsigned) made);
}

/* The text rows as LVGL's table, which draws its cells without an object each; its row height is the font's plus padding. */
static void build_table(lv_obj_t *screen)
{
    s_list = lv_table_create(screen);
    lv_obj_add_style(s_list, &s_scroller_style, LV_PART_MAIN);
    lv_obj_add_style(s_list, &s_bar_of_scroll, LV_PART_SCROLLBAR);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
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
    if (screen < SCREEN_LIST_TEXT && screen != SCREEN_BUTTONS && count > WIDGET_MAX) {
        fprintf(stderr, "lvglcmp: the native widget screens hold at most %d values\n", WIDGET_MAX);
        exit(2);
    }
    s_screen = screen;
    s_count = count;
}

/* The screen's own styles, made with its first build and inside its figures, as LumiLang makes its classes' inside a load. */
static void screen_styles(void)
{
    static bool made;
    if (made) return;
    made = true;
    if (s_screen >= SCREEN_LIST_TEXT) list_styles();
    look_styles();
    layout_styles();
    bool grid = s_screen == SCREEN_BUTTONS;
    key_styles(grid ? KEY_WIDTH : 98, grid ? KEY_HEIGHT : 44);
}

void widgets_build(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *screen = lv_obj_create(NULL);
    ground_of(screen, &hearth_body_17);
    screen_styles();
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
