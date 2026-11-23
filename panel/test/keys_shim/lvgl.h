#pragma once
/* The two LVGL types panel_keys.c's headers name, and its tick: the test links no LVGL. */
#include <stdint.h>

typedef struct _lv_display_t lv_display_t;
typedef struct { int32_t x1, y1, x2, y2; } lv_area_t;
uint32_t lv_tick_get(void);
