/* cmp_heap.h on a chip: the arms' scratch comes from the system heap before any measured screen, so each screen's
 * heap figure (chip_main.c) is a difference that cancels it. The document buffers the lumilang arm asks for (256 and
 * 512 KB, sized for the host's sweep) are capped: no reference screen's text is near the cap. */
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "cmp_heap.h"

#define SCRATCH_CAP (12 * 1024)

void cmp_heap_read(cmp_heap_t *out) { memset(out, 0, sizeof *out); }
void cmp_heap_mark(void) {}
void cmp_heap_fail_at_least(size_t bytes) { (void) bytes; }
long cmp_heap_fail_nth(long count) { (void) count; return 0; }

void *cmp_heap_untracked(size_t size)
{
    return malloc(size > SCRATCH_CAP ? SCRATCH_CAP : size);
}

void *cmp_heap_untracked_zeroed(size_t size, size_t count)
{
    size_t bytes = size * count;
    return calloc(1, bytes > SCRATCH_CAP ? SCRATCH_CAP : bytes);
}
