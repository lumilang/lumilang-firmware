#pragma once
/* The pointer both arms are touched through: an LVGL pointer indev, read by lv_timer_handler() like the panel's (@req CAP-3). */
#include <stdbool.h>
#include <stdint.h>

/* Creates the indev. `sample` sees every read, the way the panel's reads feed LumiLang's lumilang_input(); NULL for a native screen. */
void touch_pointer_open(void (*sample)(int32_t x, int32_t y, bool down));
/* What the next read reports. */
void touch_pointer_set(int32_t x, int32_t y, bool down);
