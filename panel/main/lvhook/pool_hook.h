/* @req HW-28 @req HW-55. The LVGL pool's allocator and the size it gave; lv_pool.cmake names this header (LV_MEM_POOL_INCLUDE). */
#pragma once

void *panel_lv_pool_alloc(__SIZE_TYPE__ bytes);
__SIZE_TYPE__ panel_lv_pool_bytes(void);

/* Room in the pool for the LVGL task to borrow while nothing draws; NULL when it has none, and for any other task: the pool has
 * no lock. panel_scratch_start() says which task that is. Giving back answers false for a block that is not the pool's. A host
 * has no pool to spare. @req FMT-31 */
#include <stdbool.h>
#ifdef ESP_PLATFORM
void panel_scratch_start(void);
void *panel_scratch_take(__SIZE_TYPE__ bytes);
bool panel_scratch_give(void *block);
#else
#include <stddef.h>
static inline void panel_scratch_start(void) {}
static inline void *panel_scratch_take(size_t bytes) { (void) bytes; return NULL; }
static inline bool panel_scratch_give(void *block) { (void) block; return false; }
#endif
