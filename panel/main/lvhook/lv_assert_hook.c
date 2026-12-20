/* The report LV_ASSERT_HANDLER calls (lv_assert_hook.h): compiled once into every LVGL build - the board's
 * component (panel/main/CMakeLists.txt) and the host, Android and wasm libraries (harness.lvgl_units). */
#include "lvgl.h"

#ifndef ESP_PLATFORM
#include <stdio.h>
#define PANEL_ASSERT_PRINT(...) fprintf(stderr, __VA_ARGS__)
#define PANEL_ASSERT_EXIT() __builtin_abort()
#else
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#define PANEL_ASSERT_PRINT esp_rom_printf
/* doc_guard.c reads it after the reset: a restart this hook made is a fault, the settings sheet's is not. */
RTC_NOINIT_ATTR uint32_t panel_lv_assert_restarted;
#define PANEL_ASSERT_EXIT() (panel_lv_assert_restarted = 0x44475244u, esp_restart())
int esp_app_get_elf_sha256(char *destination, size_t size);   /* esp_app_desc.h: LVGL's component does not require esp_app_format */
#endif

#ifdef ESP_PLATFORM
/* The site is the call before the return address: one byte back stays inside it when the noreturn call ends its function. */
void panel_lv_assert_fail(void)
{
    char elf[CONFIG_APP_RETRIEVE_LEN_ELF_SHA + 1];   /* all IDF keeps of the SHA (esp_app_desc.c), as the panic prints it */
    lv_mem_monitor_t pool_;
    esp_app_get_elf_sha256(elf, sizeof(elf));
    lv_mem_monitor(&pool_);
    PANEL_ASSERT_PRINT("LVGL assert: pool %u of %u B free, largest block %u B; restarting\nBacktrace: 0x%08x\nELF file SHA256: %s\n",
                       (unsigned) pool_.free_size, (unsigned) pool_.total_size, (unsigned) pool_.free_biggest_size,
                       (unsigned) ((uintptr_t) __builtin_return_address(0) - 1), elf);
    PANEL_ASSERT_EXIT();
    for (;;) {}   /* esp_restart returns as far as the compiler knows */
}
#else
void panel_lv_assert_fail(const char *site, int line)
{
    lv_mem_monitor_t pool_;
    lv_mem_monitor(&pool_);
    PANEL_ASSERT_PRINT("LVGL assert at %s:%d: pool %u of %u B free, largest block %u B; restarting\n", site, line,
                       (unsigned) pool_.free_size, (unsigned) pool_.total_size, (unsigned) pool_.free_biggest_size);
    PANEL_ASSERT_EXIT();
    for (;;) {}
}
#endif
