#pragma once
/* The touch instrument's arithmetic, LVGL-free and IDF-free: a millisecond
 * histogram for the sample and read gaps, a ring for the latest drag moves,
 * and the nearest-rank percentile of either. panel_display.c owns the state
 * and the locking; this file only counts, so panel/test/test_input_stats.c
 * can ask it the edge cases with plain cc. @req UI-90
 *
 * Nothing here allocates, copies or recurses: adding is one bounded store,
 * and a percentile is selected in place (O(n^2), n <= 64, every 30 s), so
 * the report needs neither scratch nor a stack array. */
#include <stdint.h>

/* Gaps in whole milliseconds, 0 to 47 each its own bucket; the last bucket
 * holds 48 and everything above it, so a percentile that lands there reads
 * "48 or more" - the boot-wide maximum beside it says how much more. */
#define ISTAT_HIST_TOP 48

typedef struct {
    uint16_t n[ISTAT_HIST_TOP + 1];
} istat_hist_t;

static inline uint16_t istat_sat16(uint32_t v)
{
    return v > UINT16_MAX ? UINT16_MAX : (uint16_t) v;
}

static inline void istat_hist_add(istat_hist_t *h, uint32_t ms)
{
    uint16_t *b = &h->n[ms > ISTAT_HIST_TOP ? ISTAT_HIST_TOP : ms];
    if (*b < UINT16_MAX) {
        (*b)++;
    }
}

/* The rank of the `pct`th percentile among `count` values, 1-based: the
 * smallest value with at least pct% of the values at or below it. */
static inline uint32_t istat_rank(uint32_t count, unsigned pct)
{
    uint32_t r = (count * pct + 99) / 100;
    return r ? r : 1;
}

/* The `pct`th percentile in ms, or 0 for an empty histogram. */
static inline uint16_t istat_hist_pct(const istat_hist_t *h, unsigned pct)
{
    uint32_t total = 0;
    for (int i = 0; i <= ISTAT_HIST_TOP; i++) {
        total += h->n[i];
    }
    if (!total) {
        return 0;
    }
    uint32_t want = istat_rank(total, pct), seen = 0;
    int i = 0;
    for (; i < ISTAT_HIST_TOP; i++) {
        seen += h->n[i];
        if (seen >= want) {
            break;
        }
    }
    return (uint16_t) i;
}

/* The newest `cap` values; the oldest is overwritten once it is full. */
typedef struct {
    uint16_t *v;
    uint16_t  cap, head, count;
} istat_ring_t;

static inline void istat_ring_push(istat_ring_t *r, uint32_t x)
{
    r->v[r->head] = istat_sat16(x);
    r->head = (uint16_t) ((r->head + 1) % r->cap);
    if (r->count < r->cap) {
        r->count++;
    }
}

/* The `k`th smallest (1-based) of `n` values, read in place: the value with
 * fewer than k below it and at least k at or below it. 0 when n is 0. */
static inline uint16_t istat_kth(const uint16_t *v, unsigned n, uint32_t k)
{
    for (unsigned i = 0; i < n; i++) {
        uint32_t below = 0, upto = 0;
        for (unsigned j = 0; j < n; j++) {
            below += v[j] < v[i];
            upto  += v[j] <= v[i];
        }
        if (below < k && k <= upto) {
            return v[i];
        }
    }
    return 0;
}

/* p50, p95 and the maximum of what a ring holds; zeros when it is empty. */
typedef struct {
    uint16_t p50, p95, max;
} istat_pcts_t;

static inline istat_pcts_t istat_ring_pcts(const istat_ring_t *r)
{
    unsigned n = r->count;
    istat_pcts_t p = {0, 0, 0};
    if (n) {
        p.p50 = istat_kth(r->v, n, istat_rank(n, 50));
        p.p95 = istat_kth(r->v, n, istat_rank(n, 95));
        p.max = istat_kth(r->v, n, n);
    }
    return p;
}

/* `count` events in `us` microseconds, per second; 0 over no time. */
static inline uint16_t istat_per_s(uint32_t count, uint64_t us)
{
    return us ? istat_sat16((uint32_t) ((uint64_t) count * 1000000u / us)) : 0;
}
