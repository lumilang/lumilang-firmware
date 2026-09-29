/* The port: a failed LVGL assert logs the pool and restarts (aborts on a host), never freezes in while(1). */
#pragma once

#ifdef ESP_PLATFORM
#include "esp_rom_sys.h"
#include "esp_system.h"
#define PANEL_ASSERT_PRINT esp_rom_printf
#define PANEL_ASSERT_EXIT() esp_restart()
#else
#include <stdio.h>
#include <stdlib.h>
#define PANEL_ASSERT_PRINT(...) fprintf(stderr, __VA_ARGS__)
#define PANEL_ASSERT_EXIT() abort()
#endif

#define LV_ASSERT_HANDLER                                                                                  \
    {                                                                                                      \
        lv_mem_monitor_t pool_;                                                                            \
        lv_mem_monitor(&pool_);                                                                            \
        PANEL_ASSERT_PRINT("LVGL assert at %s:%d: pool %u of %u B free, largest block %u B; restarting\n", \
                           __FILE__, __LINE__, (unsigned) pool_.free_size,                                 \
                           (unsigned) pool_.total_size, (unsigned) pool_.free_biggest_size);               \
        PANEL_ASSERT_EXIT();                                                                               \
    }
