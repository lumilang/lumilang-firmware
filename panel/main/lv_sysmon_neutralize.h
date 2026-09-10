#pragma once
/*
 * lv_display_create() shows lv_sysmon's own performance label
 * automatically whenever LV_USE_PERF_MONITOR is on (lv_display.c) - found
 * on a real QEMU boot, not read from the header first (fps_overlay.c,
 * @req UI-33), and confirmed a second time when the same auto-shown label
 * broke panel/test/lvglcmp's lumilang-vs-raw pixel identity (its printed
 * FPS/CPU digits depend on how many ticks each arm took to reach a
 * scenario). Every caller of lv_display_create() that will read a pixel
 * or a pool figure off the result calls this once, right after, so the
 * label and its periodic timer are in a known, hidden, paused state
 * before anything does.
 */
#include "lvgl.h"

static inline void lv_sysmon_neutralize(lv_display_t *disp)
{
#if LV_USE_PERF_MONITOR
    lv_sysmon_hide_performance(disp);
    lv_sysmon_performance_pause(disp);
#endif
}
