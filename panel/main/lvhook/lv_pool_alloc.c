/* @req HW-28 @req HW-55 */
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "pool_hook.h"

/* The pool the 4 MB boards without PSRAM run (HW-32): what an image of the PSRAM tier takes when the part did not boot. */
#define INTERNAL_POOL_BYTES 32768

static size_t s_bytes;

/* PSRAM first, never PSRAM-only: a PSRAM-tier image on a board missing the part must still boot (SPIRAM_IGNORE_NOTFOUND). */
void *panel_lv_pool_alloc(size_t bytes)
{
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bytes = bytes;
    if (!p) {
        s_bytes = bytes < INTERNAL_POOL_BYTES ? bytes : INTERNAL_POOL_BYTES;
        p = heap_caps_malloc(s_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    ESP_LOGI("lvpool", "%u B in %s", (unsigned) s_bytes, p && esp_ptr_external_ram(p) ? "PSRAM" : "internal RAM");
    return p;
}

/* What the last panel_lv_pool_alloc() returned: lv_mem_init() reads it after the call (patches/lvgl/0011). */
size_t panel_lv_pool_bytes(void)
{
    return s_bytes;
}
