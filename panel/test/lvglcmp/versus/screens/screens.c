/* The three screens in plain LVGL C: stock lv_obj and lv_label, the look set by style calls. With SCREENS_OWN (screens_own.c) the
 * keys are one lv_buttonmatrix and the rows one lv_table: LVGL's widgets that draw many parts as one object. */
#include <stdio.h>
#include "lvgl.h"
#include "lumilang_fonts.h"

#define BG       0x181008
#define SURFACE2 0x312821
#define FG       0xF7EFEF
#define MUTED    0xCEB2A5
#define OUTLINE  0x5A4942

/* A plain box for arrangement: no scroll, no click, no theme card look. */
static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *font, uint32_t colour, lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_width(l, lv_pct(100));
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    lv_obj_set_style_text_align(l, align, 0);
    return l;
}

void screen_value(lv_obj_t *screen)
{
    lv_obj_t *col = box(screen);
    lv_obj_set_size(col, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 4, 0);
    lv_obj_set_style_pad_column(col, 4, 0);
    text(col, "12:00:00", &hearth_title_22, FG, LV_TEXT_ALIGN_CENTER);
    text(col, "Tuesday", &hearth_label_14, MUTED, LV_TEXT_ALIGN_CENTER);
}

static void key_look(lv_style_t *style)
{
    lv_style_init(style);
    lv_style_set_bg_color(style, lv_color_hex(SURFACE2)); lv_style_set_bg_opa(style, LV_OPA_COVER);
    lv_style_set_radius(style, 6); lv_style_set_border_color(style, lv_color_hex(OUTLINE));
    lv_style_set_border_width(style, 1);
}

#if SCREENS_OWN
/* The keys as one object. Rows of a matrix share its width, so the last row's missing key is a hidden one. */
static void keys_of(lv_obj_t *column, int keys)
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
    static lv_style_t grid_style, key_style;
    lv_style_init(&grid_style);
    lv_style_set_bg_opa(&grid_style, LV_OPA_TRANSP); lv_style_set_border_width(&grid_style, 0);
    lv_style_set_radius(&grid_style, 0); lv_style_set_pad_all(&grid_style, 0);
    lv_style_set_pad_row(&grid_style, 6); lv_style_set_pad_column(&grid_style, 6);
    key_look(&key_style);
    lv_style_set_text_font(&key_style, &hearth_title_22); lv_style_set_text_color(&key_style, lv_color_hex(FG));
    lv_obj_t *matrix = lv_buttonmatrix_create(column);
    lv_obj_add_style(matrix, &grid_style, LV_PART_MAIN);
    lv_obj_add_style(matrix, &key_style, LV_PART_ITEMS);
    lv_obj_set_size(matrix, ACROSS * 83 + (ACROSS - 1) * 6, cells / ACROSS * 60 - 6);
    lv_buttonmatrix_set_map(matrix, map);
    for (int cell = keys; cell < cells; cell++) lv_buttonmatrix_set_button_ctrl(matrix, (uint32_t) cell, LV_BUTTONMATRIX_CTRL_HIDDEN);
}

/* The rows as one object. Cells touch, so the gap between rows is each cell's bottom border in the ground's colour. */
lv_obj_t *screen_list(lv_obj_t *screen, int rows)
{
    static lv_style_t table_style, cell_style;
    lv_style_init(&table_style);
    lv_style_set_bg_opa(&table_style, LV_OPA_TRANSP); lv_style_set_border_width(&table_style, 0);
    lv_style_set_radius(&table_style, 0); lv_style_set_pad_all(&table_style, 6);
    lv_style_init(&cell_style);
    lv_style_set_bg_color(&cell_style, lv_color_hex(SURFACE2)); lv_style_set_bg_opa(&cell_style, LV_OPA_COVER);
    lv_style_set_text_font(&cell_style, &hearth_body_17); lv_style_set_text_color(&cell_style, lv_color_hex(FG));
    lv_style_set_border_side(&cell_style, LV_BORDER_SIDE_BOTTOM); lv_style_set_border_width(&cell_style, 12);   /* the next cell covers half */
    lv_style_set_border_color(&cell_style, lv_color_hex(BG)); lv_style_set_radius(&cell_style, 0);
    lv_style_set_pad_left(&cell_style, 7); lv_style_set_pad_right(&cell_style, 7);
    int32_t text_height = lv_font_get_line_height(&hearth_body_17), above = (54 - text_height) / 2;
    lv_style_set_pad_top(&cell_style, above); lv_style_set_pad_bottom(&cell_style, 60 - text_height - above);
    lv_obj_t *table = lv_table_create(screen);
    lv_obj_add_style(table, &table_style, LV_PART_MAIN);
    lv_obj_add_style(table, &cell_style, LV_PART_ITEMS);
    lv_obj_set_size(table, lv_pct(100), lv_pct(100));
    lv_table_set_column_count(table, 1);
    lv_table_set_row_count(table, (uint32_t) rows);
    lv_table_set_column_width(table, 0, lv_display_get_horizontal_resolution(NULL) - 12);
    for (int row_index = 0; row_index < rows; row_index++) lv_table_set_cell_value_fmt(table, (uint32_t) row_index, 0, "Item %d", row_index);
    return table;
}
#endif

void screen_keypad(lv_obj_t *screen, int keys)
{
    lv_obj_t *col = box(screen);
    lv_obj_set_size(col, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_all(col, 6, 0);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_set_style_pad_column(col, 6, 0);
    text(col, "1000", &hearth_title_22, FG, LV_TEXT_ALIGN_RIGHT);
#if SCREENS_OWN
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    keys_of(col, keys);
#else
    lv_obj_t *row = box(col);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(row, 1);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(row, 6, 0);
    lv_obj_set_style_pad_column(row, 6, 0);
    static lv_style_t key_style, digit_style;
    key_look(&key_style);
    lv_style_set_pad_all(&key_style, 0);
    lv_style_set_width(&key_style, 83); lv_style_set_height(&key_style, 54);
    lv_style_init(&digit_style);
    lv_style_set_text_font(&digit_style, &hearth_title_22); lv_style_set_text_color(&digit_style, lv_color_hex(FG));
    lv_style_set_align(&digit_style, LV_ALIGN_CENTER);
    for (int key_index = 0; key_index < keys; key_index++) {
        lv_obj_t *key = lv_obj_create(row);
        lv_obj_remove_flag(key, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(key, &key_style, 0);
        lv_obj_t *label = lv_label_create(key);
        lv_label_set_text_fmt(label, "%d", key_index % 10);
        lv_obj_add_style(label, &digit_style, 0);
    }
#endif
}

#if !SCREENS_OWN
lv_obj_t *screen_list(lv_obj_t *screen, int rows)
{
    lv_obj_t *list = box(screen);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);   /* a finger scrolls only what it can press */
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_size(list, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list, 6, 0);
    lv_obj_set_style_pad_row(list, 6, 0);
    static lv_style_t row_style;
    lv_style_init(&row_style);
    lv_style_set_width(&row_style, lv_pct(100)); lv_style_set_height(&row_style, 54);
    lv_style_set_layout(&row_style, LV_LAYOUT_FLEX); lv_style_set_flex_flow(&row_style, LV_FLEX_FLOW_ROW);
    lv_style_set_flex_main_place(&row_style, LV_FLEX_ALIGN_START); lv_style_set_flex_cross_place(&row_style, LV_FLEX_ALIGN_CENTER);
    lv_style_set_flex_track_place(&row_style, LV_FLEX_ALIGN_CENTER);
    lv_style_set_bg_color(&row_style, lv_color_hex(SURFACE2)); lv_style_set_bg_opa(&row_style, LV_OPA_COVER);
    lv_style_set_radius(&row_style, 6); lv_style_set_border_color(&row_style, lv_color_hex(OUTLINE));
    lv_style_set_border_width(&row_style, 1); lv_style_set_pad_all(&row_style, 6);
    for (int row_index = 0; row_index < rows; row_index++) {
        lv_obj_t *row = lv_obj_create(list);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(row, &row_style, 0);
        lv_obj_t *label = lv_label_create(row);
        lv_label_set_text_fmt(label, "Item %d", row_index);
        lv_obj_set_flex_grow(label, 1);
    }
    return list;
}
#endif
