/* The three screens in plain LVGL C. A key and a row are one lv_label each, which carries its own background and border. With
 * SCREENS_OWN (screens_own.c) the keys are one lv_buttonmatrix and the rows one lv_table: LVGL's widgets that draw many parts as
 * one object. LVGL has no theme here, so nothing has to be undone. */
#include "lvgl.h"
#include "ground.h"
#include "lumilang_fonts.h"
#include "scale_screens.h"
#include "widget_screens.h"

#define BG       0x181008
#define SURFACE2 0x312821
#define SURFACE3 0x423831
#define FG       0xF7EFEF
#define MUTED    0xCEB2A5
#define OUTLINE  0x5A4942

void screen_value(lv_obj_t *screen)
{
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(screen, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(screen, 4, 0);
    lv_obj_t *time = lv_label_create(screen);
    lv_obj_set_style_text_font(time, &hearth_title_22, 0);
    lv_label_set_text(time, "12:00:00");
    lv_obj_t *day = lv_label_create(screen);
    lv_obj_set_style_text_font(day, &hearth_label_14, 0);
    lv_obj_set_style_text_color(day, lv_color_hex(MUTED), 0);
    lv_label_set_text(day, "Tuesday");
}

/* A dial of ticks and numbers: LVGL's own widget for it. */
void screen_dial(lv_obj_t *screen)
{
    const scale_screen_dial_t dial = scale_screen_dial(false, 1, 0);
    lv_obj_t *scale = lv_scale_create(screen);
    lv_obj_set_size(scale, dial.diameter, dial.diameter);
    lv_obj_center(scale);
    lv_scale_set_mode(scale, LV_SCALE_MODE_ROUND_INNER);
    lv_scale_set_range(scale, dial.min, dial.max);
    lv_scale_set_total_tick_count(scale, (uint32_t) dial.ticks);
    lv_scale_set_major_tick_every(scale, (uint32_t) dial.major_every);
    lv_scale_set_angle_range(scale, 270);
    lv_scale_set_rotation(scale, dial.from);
    lv_obj_set_style_arc_color(scale, lv_color_hex(SURFACE3), 0);
    lv_obj_set_style_arc_width(scale, dial.width, 0);
    lv_obj_set_style_line_width(scale, dial.width, 0);   /* the ticks start inside the ring by this much */
    lv_obj_set_style_line_color(scale, lv_color_hex(FG), LV_PART_INDICATOR);
    lv_obj_set_style_line_width(scale, dial.width, LV_PART_INDICATOR);
    lv_obj_set_style_length(scale, dial.length, LV_PART_INDICATOR);
    lv_obj_set_style_line_color(scale, lv_color_hex(MUTED), LV_PART_ITEMS);
    lv_obj_set_style_line_width(scale, dial.width, LV_PART_ITEMS);
    lv_obj_set_style_length(scale, dial.length * 3 / 5, LV_PART_ITEMS);
}

/* The number typed so far; returns where the keys start. */
static int32_t readout(lv_obj_t *screen)
{
    lv_obj_t *label = lv_label_create(screen);
    lv_obj_set_style_text_font(label, &hearth_title_22, 0);
    lv_label_set_text(label, "1000");
    lv_obj_align(label, LV_ALIGN_TOP_RIGHT, -6, 6);
    return 6 + lv_font_get_line_height(&hearth_title_22) + 6;
}

/* A scrollbar in a lane of its own. LVGL draws none unless a theme or a style says how. */
static void scrollbar(lv_obj_t *object)
{
    lv_obj_set_style_pad_right(object, 21, 0);
    static lv_style_t bar_style;
    lv_style_init(&bar_style);
    lv_style_set_width(&bar_style, 9); lv_style_set_pad_right(&bar_style, 6); lv_style_set_pad_ver(&bar_style, 6);
    lv_style_set_radius(&bar_style, LV_RADIUS_CIRCLE);
    lv_style_set_bg_color(&bar_style, lv_color_hex(MUTED)); lv_style_set_bg_opa(&bar_style, LV_OPA_70);
    lv_obj_add_style(object, &bar_style, LV_PART_SCROLLBAR);
}

#if SCREENS_OWN
/* An lv_buttonmatrix with the keys' look. */
static lv_obj_t *key_matrix(lv_obj_t *screen, int32_t gap)
{
    static lv_style_t key_style;
    lv_style_init(&key_style);
    lv_style_set_bg_color(&key_style, lv_color_hex(SURFACE2)); lv_style_set_bg_opa(&key_style, LV_OPA_COVER);
    lv_style_set_radius(&key_style, 6);
    lv_style_set_border_color(&key_style, lv_color_hex(OUTLINE)); lv_style_set_border_width(&key_style, 1);
    lv_style_set_text_font(&key_style, &hearth_title_22);
    lv_obj_t *matrix = lv_buttonmatrix_create(screen);
    lv_obj_set_style_pad_row(matrix, gap, 0);
    lv_obj_set_style_pad_column(matrix, gap, 0);
    lv_obj_add_style(matrix, &key_style, LV_PART_ITEMS);
    return matrix;
}

void screen_keypad(lv_obj_t *screen, int keys)
{
    enum { ACROSS = 5, MOST = 60 };
    static const char *map[MOST + MOST / ACROSS + 1];
    static const char *const digits[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    int cells = (keys + ACROSS - 1) / ACROSS * ACROSS, at = 0;
    if (cells > MOST) return;
    for (int cell = 0; cell < cells; cell++) {
        if (cell && cell % ACROSS == 0) map[at++] = "\n";
        map[at++] = digits[cell % 10];
    }
    map[at] = "";
    int32_t top = readout(screen);
    lv_obj_t *matrix = key_matrix(screen, 6);
    lv_obj_set_pos(matrix, 6, top);
    lv_obj_set_size(matrix, ACROSS * 83 + (ACROSS - 1) * 6, cells / ACROSS * 60 - 6);
    lv_buttonmatrix_set_map(matrix, map);
    /* the keys of a row share its width, so the last row's missing key is a hidden one */
    for (int cell = keys; cell < cells; cell++) lv_buttonmatrix_set_button_ctrl(matrix, (uint32_t) cell, LV_BUTTONMATRIX_CTRL_HIDDEN);
}

/* Cells touch, so the gap between rows is each cell's bottom border in the ground's colour. */
lv_obj_t *screen_list(lv_obj_t *screen, int rows)
{
    int32_t line = lv_font_get_line_height(&hearth_body_17), above = (54 - line) / 2;
    static lv_style_t cell_style;
    lv_style_init(&cell_style);
    lv_style_set_bg_color(&cell_style, lv_color_hex(SURFACE2)); lv_style_set_bg_opa(&cell_style, LV_OPA_COVER);
    lv_style_set_border_side(&cell_style, LV_BORDER_SIDE_BOTTOM); lv_style_set_border_width(&cell_style, 12);   /* the next cell covers half */
    lv_style_set_border_color(&cell_style, lv_color_hex(BG));
    lv_style_set_pad_hor(&cell_style, 7);
    lv_style_set_pad_top(&cell_style, above); lv_style_set_pad_bottom(&cell_style, 60 - line - above);
    lv_obj_t *table = lv_table_create(screen);
    lv_obj_set_size(table, 480, 320);
    lv_obj_set_style_pad_all(table, 6, 0);
    scrollbar(table);
    lv_obj_add_style(table, &cell_style, LV_PART_ITEMS);
    lv_table_set_column_count(table, 1);
    lv_table_set_column_width(table, 0, 480 - 6 - 21);
    lv_table_set_row_count(table, (uint32_t) rows);
    for (int row = 0; row < rows; row++) lv_table_set_cell_value_fmt(table, (uint32_t) row, 0, "Item %d", row);
    return table;
}

void screen_buttons(lv_obj_t *screen)
{
    static const char *const map[] = {"0", "1", "2", "3", "\n", "4", "5", "6", "7", "\n", "8", "9", "0", "1", ""};
    lv_obj_t *matrix = key_matrix(screen, KEY_GAP);
    lv_obj_set_style_bg_color(matrix, lv_color_hex(SURFACE3), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_pos(matrix, KEY_GAP, KEY_GAP);
    lv_obj_set_size(matrix, 4 * KEY_WIDTH + 3 * KEY_GAP, 3 * KEY_HEIGHT + 2 * KEY_GAP);
    lv_buttonmatrix_set_map(matrix, map);
}
#else
/* Twelve buttons a finger can press: the page's tap. */
void screen_buttons(lv_obj_t *screen)
{
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_all(screen, KEY_GAP, 0);
    lv_obj_set_style_pad_row(screen, KEY_GAP, 0);
    lv_obj_set_style_pad_column(screen, KEY_GAP, 0);
    static lv_style_t button_style, pressed_style;
    lv_style_init(&button_style);
    lv_style_set_size(&button_style, KEY_WIDTH, KEY_HEIGHT);
    lv_style_set_bg_color(&button_style, lv_color_hex(SURFACE2)); lv_style_set_bg_opa(&button_style, LV_OPA_COVER);
    lv_style_set_radius(&button_style, 6);
    lv_style_set_border_color(&button_style, lv_color_hex(OUTLINE)); lv_style_set_border_width(&button_style, 1);
    lv_style_set_text_font(&button_style, &hearth_title_22);
    lv_style_init(&pressed_style);
    lv_style_set_bg_color(&pressed_style, lv_color_hex(SURFACE3));
    for (int index = 0; index < 12; index++) {
        lv_obj_t *button = lv_button_create(screen);
        lv_obj_add_style(button, &button_style, 0);
        lv_obj_add_style(button, &pressed_style, LV_STATE_PRESSED);
        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text_fmt(label, "%d", index % 10);
        lv_obj_center(label);
    }
}

void screen_keypad(lv_obj_t *screen, int keys)
{
    key_grid(screen, readout(screen), keys, &hearth_title_22);
}

lv_obj_t *screen_list(lv_obj_t *screen, int rows)
{
    lv_obj_t *list = lv_obj_create(screen);
    lv_obj_set_size(list, 480, 320);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list, 6, 0);
    lv_obj_set_style_pad_row(list, 6, 0);
    scrollbar(list);
    static lv_style_t row_style;
    card_look(&row_style, 54, &hearth_body_17);
    lv_style_set_width(&row_style, 480 - 6 - 21);
    lv_style_set_pad_hor(&row_style, 6);
    for (int row = 0; row < rows; row++) {
        lv_obj_t *label = lv_label_create(list);
        lv_obj_add_style(label, &row_style, 0);
        lv_label_set_text_fmt(label, "Item %d", row);
    }
    return list;
}
#endif
