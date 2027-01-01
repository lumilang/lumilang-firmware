#pragma once
/* The heap_caps surface a plugin calls: the host has one heap, so a
 * capability preference is honoured by malloc. */
#include <stdlib.h>

#include <stdint.h>

#define MALLOC_CAP_8BIT     (1 << 2)
#define MALLOC_CAP_SPIRAM   (1 << 10)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_DEFAULT  (1 << 12)

/* Internal RAM as large as a test says it is, and no PSRAM unless a test
 * gives it some: then a PSRAM request is malloc's, and free that much. */
__attribute__((weak)) size_t fake_heap_internal_free = SIZE_MAX;
__attribute__((weak)) size_t fake_heap_spiram_free = 0;

static inline int fake_heap_has(uint32_t caps)
{
    return !(caps & MALLOC_CAP_SPIRAM) || fake_heap_spiram_free;
}

static inline void *heap_caps_malloc_prefer(size_t size, size_t num, ...)
{
    (void) num;
    return malloc(size);
}

static inline void *heap_caps_realloc(void *p, size_t size, uint32_t caps)
{
    return fake_heap_has(caps) ? realloc(p, size) : NULL;
}

static inline void *heap_caps_calloc(size_t count, size_t size, uint32_t caps) { return fake_heap_has(caps) ? calloc(count, size) : NULL; }
static inline void *heap_caps_malloc(size_t size, uint32_t caps)
{
    return heap_caps_realloc(NULL, size, caps);
}

static inline size_t heap_caps_get_free_size(uint32_t caps)
{
    return (caps & MALLOC_CAP_SPIRAM) ? fake_heap_spiram_free : fake_heap_internal_free;
}

/* The host heap has no low-water mark; the free figure stands in for it. */
static inline size_t heap_caps_get_minimum_free_size(uint32_t caps)
{
    return heap_caps_get_free_size(caps);
}

/* Only whether PSRAM is there is asked of it. */
static inline size_t heap_caps_get_total_size(uint32_t caps)
{
    return (size_t) fake_heap_has(caps) * SIZE_MAX;
}

static inline void heap_caps_free(void *p) { free(p); }

/* Declared only: a test that compiles a source calling them defines them. */
void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);   // namecheck: ok ESP-IDF's name
size_t heap_caps_get_allocated_size(void *block);

static inline size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    return heap_caps_get_free_size(caps);
}
