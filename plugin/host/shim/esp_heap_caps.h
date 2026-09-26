#pragma once
/* The heap_caps surface a plugin calls: the host has one heap, so a
 * capability preference is honoured by malloc. @req PLAB-20 */
#include <stdlib.h>

#define MALLOC_CAP_8BIT   (1 << 2)
#define MALLOC_CAP_SPIRAM (1 << 10)

static inline void *heap_caps_malloc_prefer(size_t size, size_t num, ...)
{
    (void) num;
    return malloc(size);
}

static inline void heap_caps_free(void *p) { free(p); }
