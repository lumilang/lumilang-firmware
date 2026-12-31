#pragma once
/*
 * The widget screens' numbers, one copy for both arms (@req CAP-3): arcs, bars, a slider, buttons, and a mixed page, on a
 * 480x320 display. The lumilang arm writes each as a document (widgets_lumilang.c), the stock arm as LVGL's own widget classes
 * lv_arc, lv_bar, lv_slider and lv_button (widgets_native.c). Sizes are pixels and colours are hex, so no unit rounding or
 * theme lookup separates the two: what is left between them is how each draws the widget, and `diff_px` says how far.
 */
#include <stdint.h>

#define WIDGET_TRACK     0x524942
#define WIDGET_LIT       0xFFA66B
#define WIDGET_KEY       0x393029
#define WIDGET_KEY_HELD  0x524942
#define WIDGET_KEY_LINE  0x63554A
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

/* The long lists (lists.py): rows of one text, or rich rows of an icon, a title over a subtitle and a toggle; a 2 px gap shows
 * the ground between them. The text and toggle inset 16 px from the row's ends, the rich row's parts sit 12 px apart. */
#define LIST_TEXT_HEIGHT 48
#define LIST_RICH_HEIGHT 64
#define LIST_GAP         2
#define LIST_INSET       16
#define LIST_RICH_GAP    12
#define LIST_ICON        24
#define LIST_TOGGLE_WIDTH  52
#define LIST_TOGGLE_HEIGHT 28
#define LIST_MUTED       0xCEB2A5   /* the theme's muted, on a subtitle and an off knob */
#define LIST_GROUND      0x181008   /* the theme's ground, between the rows */
#define LIST_ON_KNOB     0x100800   /* the theme's on-accent, an on knob */
#define LIST_ROWS_MAX    1000
