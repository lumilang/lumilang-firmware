/*
 * A six-line console on LVGL's top layer.
 *
 * Two tasks are involved and only one of them may touch LVGL: whoever answers
 * a control verb runs on the channel's reader task, and everything here that
 * draws runs on the LVGL task via sim_control_service(). So logging copies
 * into a ring and sets a flag, and the flag is what crosses the boundary -
 * not a widget pointer.
 */
/* @req NET-3 */
#include "net_console.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "lvgl.h"

#include "board.h"

/* Four lines at the only small font this build carries. A strip any taller
 * starts competing with the app for the screen, which would make the
 * console something people want removed. */
#define LINES 4
#define COLS  52

static char s_ring[LINES][COLS];
static int s_head;                       /* next slot to write */
static volatile bool s_dirty;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static lv_obj_t *s_panel;
static lv_obj_t *s_label;

void net_console_log(const char *fmt, ...)
{
    char line[COLS];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    portENTER_CRITICAL(&s_lock);
    memcpy(s_ring[s_head], line, sizeof(line));
    s_head = (s_head + 1) % LINES;
    s_dirty = true;
    portEXIT_CRITICAL(&s_lock);
}

static void build(void)
{
    /* The top layer, so it survives a view being replaced - and it does not
     * take input, because the console is something to read while somebody
     * else drives, not a control. */
    lv_obj_t *top = lv_layer_top();
    s_panel = lv_obj_create(top);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_panel, BOARD_LCD_H_RES, 74);
    lv_obj_align(s_panel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(0x0b0f14), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_panel, 0, 0);
    lv_obj_set_style_radius(s_panel, 0, 0);
    lv_obj_set_style_pad_all(s_panel, 4, 0);

    s_label = lv_label_create(s_panel);
    lv_obj_set_width(s_label, BOARD_LCD_H_RES - 8);
    lv_label_set_long_mode(s_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(s_label, lv_color_hex(0x7fd6a2), 0);
    lv_obj_set_style_text_font(s_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_line_space(s_label, 1, 0);
    lv_label_set_text(s_label, "");
}

void net_console_service(void)
{
    if (!s_dirty) {
        return;
    }
    char text[LINES * COLS];
    size_t at = 0;

    portENTER_CRITICAL(&s_lock);
    s_dirty = false;
    for (int i = 0; i < LINES; i++) {
        const char *l = s_ring[(s_head + i) % LINES];
        if (!l[0]) {
            continue;
        }
        int n = snprintf(text + at, sizeof(text) - at, "%s\n", l);
        if (n > 0) {
            at += (size_t) n;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    if (at && text[at - 1] == '\n') {
        text[at - 1] = '\0';
    }
    if (!s_panel) {
        build();
    }
    lv_label_set_text(s_label, text);
}
