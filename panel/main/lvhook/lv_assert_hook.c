/* The report LV_ASSERT_HANDLER calls (lv_assert_hook.h): compiled once into every LVGL build - the board's
 * component (panel/main/CMakeLists.txt) and the host, Android and wasm libraries (harness.lvgl_units). */
#include "lvgl.h"

#ifndef ESP_PLATFORM
#include <stdio.h>
#define PANEL_ASSERT_PRINT(...) fprintf(stderr, __VA_ARGS__)
#define PANEL_ASSERT_EXIT() __builtin_abort()
#else
#include "esp_rom_sys.h"
#include "esp_system.h"
#define PANEL_ASSERT_PRINT esp_rom_printf
#define PANEL_ASSERT_EXIT() esp_restart()
#endif

void panel_lv_assert_fail(const char *site, int line)
{
    lv_mem_monitor_t pool_;
    lv_mem_monitor(&pool_);
    PANEL_ASSERT_PRINT("LVGL assert at %s:%d: pool %u of %u B free, largest block %u B; restarting\n", site, line,
                       (unsigned) pool_.free_size, (unsigned) pool_.total_size, (unsigned) pool_.free_biggest_size);
    PANEL_ASSERT_EXIT();
    for (;;) {}   /* esp_restart returns as far as the compiler knows */
}
