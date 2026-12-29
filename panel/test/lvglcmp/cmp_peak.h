#pragma once
/* What a screen holds and the most it held: the wrapped system heap (cmp_heap.c) and LVGL's pool together, sampled after every
 * allocation of either allocator, the same way for every arm. See cmp_peak.c. */
#include <stddef.h>

typedef struct {
    size_t heap;    /* system heap held now */
    size_t pool;    /* LVGL pool held now */
    size_t peak;    /* the most the two held together since the last mark */
} cmp_both_t;

/* Samples now and fills `out`; false, and nothing sampled, unless the run asked for it (LVGLCMP_PEAK=1). */
int cmp_peak_read(cmp_both_t *out);
void cmp_peak_mark(void);
void cmp_peak_sample(void);
