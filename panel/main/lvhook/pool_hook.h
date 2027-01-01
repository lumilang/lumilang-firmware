/* @req HW-28 @req HW-55. The LVGL pool's allocator and the size it gave; lv_pool.cmake names this header (LV_MEM_POOL_INCLUDE). */
#pragma once

void *panel_lv_pool_alloc(__SIZE_TYPE__ bytes);
__SIZE_TYPE__ panel_lv_pool_bytes(void);

/* The task LVGL runs on, set as it is created: the pool has no lock, so only that task borrows from it for the bundle decoder
 * (lumibundle.h lumibundle_borrow()), and only while a screen loads, when nothing draws. A host has no such pool: its variable is set and never read. @req FMT-31 */
#ifdef ESP_PLATFORM
extern void *panel_lvgl_task;
#else
static void *panel_lvgl_task;
#endif
