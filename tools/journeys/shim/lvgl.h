/* @req WEB-111. The two LVGL calls panel_confirm.c makes: its timer, run by the host loop, and a point on an unturned display. */
#pragma once
#include <stdint.h>

typedef struct lv_timer lv_timer_t;
typedef struct lv_display lv_display_t;
typedef struct { int32_t x, y; } lv_point_t;
typedef struct { int32_t x1, y1, x2, y2; } lv_area_t;
lv_timer_t *lv_timer_create(void (*run)(lv_timer_t *timer), uint32_t period_ms, void *data);
static inline lv_display_t *lv_display_get_default(void) { return 0; }
static inline void lv_display_rotate_point(lv_display_t *display, lv_point_t *point) { (void) display; (void) point; }
