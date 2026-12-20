/* The port: a failed LVGL assert logs the pool and restarts (aborts on a host), never freezes in while(1).
 * A call, not the report inline: LVGL asserts in its hot paths, and the report's local and formatting
 * at every site changed how they inline (sunburst +5%, benchmarks/idle-cost.yml). The report is in lv_assert_hook.c.
 * On the chip the call carries nothing and the report names its return address (tools/evidence_decode.py makes it
 * file and line), so no site stores a file name; host builds keep file and line for fuzz and sanitizer triage. */
#pragma once

#ifdef ESP_PLATFORM
void panel_lv_assert_fail(void) __attribute__((noreturn, cold));
/* The call is asm with its line in the text: GCC folds identical noreturn calls into one (cross-jumping, tail merging),
 * whose address names one check of several. tools/assert_sites.py holds every linked image to one call per check. */
#define PANEL_ASSERT_TEXT(line) #line
#define PANEL_ASSERT_LINE(line) PANEL_ASSERT_TEXT(line)
#ifdef __XTENSA__
#define PANEL_ASSERT_CALL "call8 panel_lv_assert_fail"
#else
#define PANEL_ASSERT_CALL "call panel_lv_assert_fail"
#endif
#define LV_ASSERT_HANDLER { __asm__ volatile(PANEL_ASSERT_CALL " # " PANEL_ASSERT_LINE(__LINE__)); __builtin_unreachable(); }
#else
void panel_lv_assert_fail(const char *site, int line) __attribute__((noreturn, cold));
#define LV_ASSERT_HANDLER { panel_lv_assert_fail(__FILE__, __LINE__); }
#endif

/* @req HW-28. The LVGL pool's allocator, selected by -DLV_MEM_POOL_ALLOC (panel/main/CMakeLists.txt) on the PSRAM tier only. */
void *panel_lv_pool_alloc(__SIZE_TYPE__ bytes);
