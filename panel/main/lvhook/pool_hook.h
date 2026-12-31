/* @req HW-28 @req HW-55. The LVGL pool's allocator and the size it gave; lv_pool.cmake names this header (LV_MEM_POOL_INCLUDE). */
#pragma once

void *panel_lv_pool_alloc(__SIZE_TYPE__ bytes);
__SIZE_TYPE__ panel_lv_pool_bytes(void);

/* Room for a text the LVGL task holds while nothing draws: the pool's, which is idle then, else the heap's; given back to
 * the one that lent it. A host has no such pool to spare and lends from its heap. @req FMT-31 */
#ifdef ESP_PLATFORM
void *panel_scratch_take(__SIZE_TYPE__ bytes);
void panel_scratch_give(void *block);
#else
#include <stdlib.h>
static inline void *panel_scratch_take(size_t bytes) { return malloc(bytes); }
static inline void panel_scratch_give(void *block) { free(block); }
#endif
