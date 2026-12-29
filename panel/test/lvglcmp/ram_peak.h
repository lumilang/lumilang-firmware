#pragma once
/* The peak of the internal heap and the LVGL pool together, sampled after every allocation of either allocator: the heap's own
 * hook (CONFIG_HEAP_USE_HOOKS) and a link wrap of LVGL's (--wrap=lv_malloc_core,--wrap=lv_realloc_core). Include in one file
 * of a program built for RAM only, never one whose flash is measured. A block moved inside one realloc is counted once. */
#include <stdbool.h>
#include <stdint.h>
#include "esp_heap_caps.h"
#include "lvgl.h"

static size_t s_peak;
static volatile bool s_watching;

static size_t peak_both(void)
{
    lv_mem_monitor_t pool;
    lv_mem_monitor(&pool);
    return heap_caps_get_total_size(MALLOC_CAP_INTERNAL) - heap_caps_get_free_size(MALLOC_CAP_INTERNAL) + pool.total_size - pool.free_size;
}

static void peak_sample(void)
{
    if (!s_watching) return;
    size_t now = peak_both();
    if (now > s_peak) s_peak = now;
}

void esp_heap_trace_alloc_hook(void *block, size_t size, uint32_t caps) { (void) block; (void) size; (void) caps; peak_sample(); }
void esp_heap_trace_free_hook(void *block) { (void) block; }

void *__real_lv_malloc_core(size_t size);
void *__wrap_lv_malloc_core(size_t size) { void *block = __real_lv_malloc_core(size); peak_sample(); return block; }
void *__real_lv_realloc_core(void *old, size_t size);
void *__wrap_lv_realloc_core(void *old, size_t size) { void *block = __real_lv_realloc_core(old, size); peak_sample(); return block; }

/* Starts watching; returns what is held now. */
static inline size_t peak_start(void)
{
    size_t now = peak_both();
    s_peak = now;
    s_watching = true;
    return now;
}

/* Stops watching; returns the peak over `held_before`. */
static inline size_t peak_stop(size_t held_before)
{
    peak_sample();
    s_watching = false;
    return s_peak - held_before;
}
