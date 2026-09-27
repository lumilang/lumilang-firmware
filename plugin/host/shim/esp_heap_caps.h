#pragma once
/* The heap_caps surface a plugin calls: the host has one heap, so a
 * capability preference is honoured by malloc. @req PLAB-20 */
#include <stdlib.h>

#include <stdint.h>

#define MALLOC_CAP_8BIT     (1 << 2)
#define MALLOC_CAP_SPIRAM   (1 << 10)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_DEFAULT  (1 << 12)

/* No PSRAM here, and internal RAM as large as a test says it is. */
__attribute__((weak)) size_t fake_heap_internal_free = SIZE_MAX;

static inline void *heap_caps_malloc_prefer(size_t size, size_t num, ...)
{
    (void) num;
    return malloc(size);
}

static inline void *heap_caps_malloc(size_t size, uint32_t caps)
{
    return (caps & MALLOC_CAP_SPIRAM) ? NULL : malloc(size);
}

static inline size_t heap_caps_get_free_size(uint32_t caps)
{
    return (caps & MALLOC_CAP_SPIRAM) ? 0 : fake_heap_internal_free;
}

static inline void heap_caps_free(void *p) { free(p); }

static inline size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    return heap_caps_get_free_size(caps);
}
