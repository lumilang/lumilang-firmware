#pragma once
/*
 * The widget screens' numbers, one copy for both arms (@req CAP-3): arcs, bars, a slider, buttons, and a mixed page, on a
 * 480x320 display. The lumilang arm writes each as a document (widgets_lumilang.c), the stock arm as LVGL's own widget classes
 * lv_arc, lv_bar, lv_slider and lv_button (widgets_native.c). Sizes are pixels and colours are hex, so no unit rounding or
 * theme lookup separates the two: what is left between them is how each draws the widget, and `diff_px` says how far.
 */
#include <stdint.h>

#define WIDGET_TRACK     0x423831
#define WIDGET_LIT       0xFFA66B
#define WIDGET_KEY       0x312821
#define WIDGET_KEY_HELD  0x423831
#define WIDGET_KEY_LINE  0x5A4942
#define WIDGET_TEXT      0xF7EFEF

#define ARC_FROM 135
#define ARC_TO   45
#define BAR_WIDTH   400
#define BAR_HEIGHT  20
#define BAR_PITCH   34
#define SLIDER_WIDTH  400
#define SLIDER_HEIGHT 20
#define KEY_WIDTH   96
#define KEY_HEIGHT  56
#define KEY_GAP     8
#define PAGE_ROW_HEIGHT 64
#define PAGE_GAP        8
#define PAGE_PADDING    12

typedef enum { PAGE_BAR_ROW, PAGE_SLIDER_ROW, PAGE_ARC_ROW, PAGE_KEY_ROW, PAGE_ROW_KINDS } page_row_kind_t;

/* Ring `index` of `count` concentric arcs: one gauge is 260 across and 20 wide, a ring's arcs step in by 40. */
static inline int arc_diameter(int count, int index) { return count == 1 ? 260 : 300 - 40 * index; }
static inline int arc_width(int count) { return count == 1 ? 20 : 14; }

/* The value a widget shows at `step`, 0..100: the same series in both arms, so a sweep moves every widget every frame. */
static inline int widget_value(int index, int step) { return (20 + 11 * index + 7 * step) % 101; }
