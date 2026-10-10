/* The LVGL pool as lv_init() makes it, then filled to its end and emptied. @req HW-55 */
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "lvgl.h"

#define MAX_BLOCKS 128

void app_main(void)
{
    size_t int0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    lv_init();
    size_t taken = int0 - heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    /* 1 KB blocks until the pool says no; the first one sits at the pool's lowest address. */
    static void *blocks[MAX_BLOCKS];
    int n = 0;
    void *p;
    while (n < MAX_BLOCKS && (p = lv_malloc(1024)) != NULL) {
        blocks[n++] = p;
    }
    printf("@@POOL spiram %u total %u free %u taken_internal %u where %s kb_blocks %d\n",
           (unsigned) heap_caps_get_total_size(MALLOC_CAP_SPIRAM), (unsigned) m.total_size, (unsigned) m.free_size,
           (unsigned) taken, n && esp_ptr_external_ram(blocks[0]) ? "psram" : "internal", n);
    for (int i = 0; i < n; i++) {
        lv_free(blocks[i]);
    }
    lv_mem_monitor(&m);
    printf("@@POOL emptied free %u\n@@POOL done\n", (unsigned) m.free_size);
    for (;;) {
        vTaskDelay(100);
    }
}
