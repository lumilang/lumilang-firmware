/* @req CAP-1 @req HW-28 @req HW-55. LVGL's pool on ESP-IDF's multi_heap; lv_mem_monitor() must keep the built-in core's figures (raw block sizes). */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "multi_heap.h"
#include "pool_hook.h"

#if LV_USE_STDLIB_MALLOC != LV_STDLIB_CUSTOM
#error "this core replaces the built-in LVGL core: the lvhook cmake adds it only with CONFIG_LV_USE_CUSTOM_MALLOC"
#endif
#if LV_USE_OS != LV_OS_NONE
#error "the pool has no lock (no multi_heap_set_lock), as the built-in core without an OS had none: LVGL runs on one task"
#endif
/* Heap poisoning (SEC-2's bench) builds and stays correct, but its canaries move the monitor's figures off benchmarks/pool-floor.json. */
_Static_assert(CONFIG_PANEL_LVGL_POOL_SIZE % sizeof(uint32_t) == 0, "the pool is an array of words");

#ifdef LV_MEM_POOL_BYTES
#define POOL_BYTES LV_MEM_POOL_BYTES
#else
#define POOL_BYTES ((size_t) CONFIG_PANEL_LVGL_POOL_SIZE)
#endif

static multi_heap_handle_t pool;   /* the pool's first byte: multi_heap_register() answers its aligned start */
static size_t used_bytes, most_used_bytes;   /* LVGL's cur_used and max_used: block sizes, headers excluded */

void lv_mem_init(void)
{
#ifdef LV_MEM_POOL_ALLOC
    void *memory = LV_MEM_POOL_ALLOC(CONFIG_PANEL_LVGL_POOL_SIZE);   /* first: POOL_BYTES reads what this call decided */
#else
    static uint32_t work_mem_int[CONFIG_PANEL_LVGL_POOL_SIZE / sizeof(uint32_t)];   // namecheck: ok named as LVGL's: plugc's HW-28 gate reads it
    void *memory = work_mem_int;
#endif
    pool = memory ? multi_heap_register(memory, POOL_BYTES) : NULL;
    LV_ASSERT_MALLOC(pool);
}

void lv_mem_deinit(void)
{
}

static void count_used(size_t released, size_t taken)
{
    used_bytes = used_bytes > released ? used_bytes - released : 0;
    used_bytes += taken;
    if (used_bytes > most_used_bytes) most_used_bytes = used_bytes;
}

void *lv_malloc_core(size_t size)
{
    void *block = multi_heap_malloc(pool, size);
    if (block) count_used(0, multi_heap_get_allocated_size(pool, block));
    return block;
}

void *lv_realloc_core(void *block, size_t new_size)
{
    size_t before = block ? multi_heap_get_allocated_size(pool, block) : 0;
    void *moved = multi_heap_realloc(pool, block, new_size);
    if (moved) count_used(before, multi_heap_get_allocated_size(pool, moved));
    return moved;
}

void lv_free_core(void *block)   /* never NULL: lv_free() returns first */
{
    count_used(multi_heap_get_allocated_size(pool, block), 0);
    multi_heap_free(pool, block);
}

static TaskHandle_t lvgl_task;

void panel_scratch_start(void) { lvgl_task = xTaskGetCurrentTaskHandle(); }

void *panel_scratch_take(size_t bytes) { return xTaskGetCurrentTaskHandle() == lvgl_task ? lv_malloc_core(bytes) : NULL; }

bool panel_scratch_give(void *block)
{
    if ((uintptr_t) block - (uintptr_t) pool >= POOL_BYTES) return false;
    lv_free_core(block);
    return true;
}

static bool count_block(void *block, size_t size, int used, void *user)
{
    lv_mem_monitor_t *monitor = user;
    (void) block;
    monitor->total_size += size;
    if (used) {
        monitor->used_cnt++;
    } else {
        monitor->free_cnt++;
        monitor->free_size += size;
        if (size > monitor->free_biggest_size) monitor->free_biggest_size = size;
    }
    return true;
}

/* @cost O(blocks): walks the pool, as the built-in core did; call it from the LVGL task (ctrl_channel.c says why). */
void lv_mem_monitor_core(lv_mem_monitor_t *monitor)
{
    multi_heap_walk(pool, count_block, monitor);   /* lv_mem_monitor() zeroed it */
    monitor->used_pct = 100 - (uint64_t) 100U * monitor->free_size / monitor->total_size;
    monitor->frag_pct = monitor->free_size ? 100 - (uint64_t) monitor->free_biggest_size * 100U / monitor->free_size : 0;
    monitor->max_used = most_used_bytes;
}

lv_result_t lv_mem_test_core(void)
{
    return multi_heap_check(pool, false) ? LV_RESULT_OK : LV_RESULT_INVALID;
}
