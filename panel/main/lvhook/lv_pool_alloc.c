/* @req HW-28 */
#include "esp_heap_caps.h"

/* Never SPIRAM-only: a PSRAM-tier image on a board missing the part must still boot (SPIRAM_IGNORE_NOTFOUND). */
void *panel_lv_pool_alloc(size_t bytes)
{
    return heap_caps_malloc_prefer(bytes, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
