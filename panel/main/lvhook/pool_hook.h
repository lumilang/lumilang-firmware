/* @req HW-28 @req HW-55. The LVGL pool's allocator and the size it gave; lv_pool.cmake names this header (LV_MEM_POOL_INCLUDE). */
#pragma once

void *panel_lv_pool_alloc(__SIZE_TYPE__ bytes);
__SIZE_TYPE__ panel_lv_pool_bytes(void);
