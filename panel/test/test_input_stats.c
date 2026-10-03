/* The touch instrument's arithmetic, asked directly: the gap histogram and its
 * percentiles, the move ring's wrap and saturation, the nearest-rank
 * percentiles selected in place, and a rate over no time. @req UI-90
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -o test_input_stats test_input_stats.c -I../main && ./test_input_stats
 */
#include <stdio.h>
#include <string.h>

#include "input_stats.h"

static int checks, fails;

static void eq(long got, long want, const char *what)
{
    checks++;
    if (got != want) {
        fails++;
        printf("  FAIL  %s: got %ld, want %ld\n", what, got, want);
    } else {
        printf("  ok    %s\n", what);
    }
}

static void hist(void)
{
    istat_hist_t h;
    memset(&h, 0, sizeof h);
    eq(istat_hist_pct(&h, 50), 0, "an empty histogram says 0");
    for (int i = 0; i < 95; i++) {
        istat_hist_add(&h, 10);
    }
    for (int i = 0; i < 5; i++) {
        istat_hist_add(&h, 33);
    }
    eq(istat_hist_pct(&h, 50), 10, "95 polls at 10 ms and 5 at 33: p50 is 10");
    eq(istat_hist_pct(&h, 95), 10, "p95 is the 95th of 100, still 10");
    istat_hist_add(&h, 33);
    eq(istat_hist_pct(&h, 95), 33, "one more slow one and the 95th of 101 is 33");
    istat_hist_add(&h, 4000);
    eq(h.n[ISTAT_HIST_TOP], 1, "a 4 s gap lands in the top bucket");
    eq(istat_hist_pct(&h, 100), ISTAT_HIST_TOP, "and reads as 48, 48 or more");

    memset(&h, 0, sizeof h);
    h.n[7] = UINT16_MAX;
    istat_hist_add(&h, 7);
    eq(h.n[7], UINT16_MAX, "a full bucket saturates rather than wrapping to 0");
}

static void ring(void)
{
    uint16_t v[4];
    istat_ring_t r = {v, 4, 0, 0};
    istat_ring_push(&r, 1);
    istat_ring_push(&r, 2);
    eq(r.count, 2, "two pushed, two held");
    eq(v[0] + v[1], 3, "in the first two slots");
    for (uint32_t x = 3; x <= 6; x++) {
        istat_ring_push(&r, x);
    }
    eq(r.count, 4, "six pushed into four: four held");
    eq(v[0] + v[1] + v[2] + v[3], 3 + 4 + 5 + 6, "the newest four, 1 and 2 overwritten");
    istat_ring_push(&r, 70000);
    eq(v[2], UINT16_MAX, "70000 saturates to 65535 rather than wrapping");
}

static istat_pcts_t of(uint16_t *v, unsigned n)
{
    istat_ring_t r = {v, (uint16_t) (n ? n : 1), 0, (uint16_t) n};
    return istat_ring_pcts(&r);
}

static void pcts(void)
{
    uint16_t none[1] = {0};
    istat_pcts_t p = of(none, 0);
    eq(p.p50 + p.p95 + p.max, 0, "no moves: zeros");

    uint16_t one[1] = {42};
    p = of(one, 1);
    eq(p.p50, 42, "one move is its own p50");
    eq(p.p95, 42, "and its own p95");

    uint16_t v[64];
    for (int i = 0; i < 64; i++) {
        v[i] = (uint16_t) (64 - i);     /* 64 down to 1, unsorted */
    }
    p = of(v, 64);
    eq(p.p50, 32, "1..64: p50 is the 32nd, 32");
    eq(p.p95, 61, "p95 is the 61st, 61");
    eq(p.max, 64, "max is 64");
    eq(v[0] == 64 && v[63] == 1, 1, "and the ring is left as it was");

    uint16_t w[64];
    for (int i = 0; i < 64; i++) {
        w[i] = (uint16_t) (i % 2 ? 30 : 60);
    }
    p = of(w, 64);
    eq(p.p50, 30, "half at 30, half at 60: p50 is 30, ties counted");
    eq(p.p95, 60, "p95 is 60");

    uint16_t same[5] = {7, 7, 7, 7, 7};
    p = of(same, 5);
    eq(p.p50 + p.p95 + p.max, 21, "all equal: every percentile is that value");
}

static void rates(void)
{
    eq(istat_per_s(52, 1000000), 52, "52 moves in a second");
    eq(istat_per_s(26, 500000), 52, "26 in half a second is 52 a second");
    eq(istat_per_s(5, 0), 0, "a single write spans no time: 0, not a division by it");
    eq(istat_rank(0, 50), 1, "rank of nothing is clamped to 1");
}

int main(void)
{
    hist();
    ring();
    pcts();
    rates();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
