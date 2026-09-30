#pragma once
#include "lvgl.h"

/* `disp` was created at w/d x h/d; see density_theme.c. */
void density_theme(lv_display_t *disp, int d, int32_t w, int32_t h);
