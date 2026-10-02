/* The port: a failed LVGL assert logs the pool and restarts (aborts on a host), never freezes in while(1).
 * A call, not the report inline: LVGL asserts in its hot paths, and the report's local and formatting
 * at every site changed how they inline (sunburst +5%, benchmarks/idle-cost.yml). The report is in lv_assert_hook.c. */
#pragma once

void panel_lv_assert_fail(const char *site, int line) __attribute__((noreturn, cold));

/* @req HW-28. The LVGL pool's allocator, selected by -DLV_MEM_POOL_ALLOC (panel/main/CMakeLists.txt) on the PSRAM tier only. */
void *panel_lv_pool_alloc(__SIZE_TYPE__ bytes);

#define LV_ASSERT_HANDLER { panel_lv_assert_fail(__FILE__, __LINE__); }
