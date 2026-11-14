#pragma once
/* The heap this harness's own code holds, exactly, with its peak.
 *
 * See cmp_heap.c for what the boundary includes - and, importantly, that it
 * excludes LVGL's pool, which lv_mem_monitor() reports separately. */
#include <stddef.h>

typedef struct {
    size_t live;    /* bytes handed out and not yet freed */
    size_t peak;    /* the high-water mark since the last cmp_heap_mark() */
    size_t calls;   /* allocations, for the size distribution's denominator */
} cmp_heap_t;

void cmp_heap_read(cmp_heap_t *out);

/* realloc() into the account and into LumiLang's own inside it: lumilang_port_host.c's, where this file is linked. */
void *cmp_heap_lumilang_realloc(void *p, size_t n);
/* LumiLang's own account: the blocks cmp_heap_lumilang_realloc() handed out, still held. */
void cmp_heap_read_lumilang(cmp_heap_t *out);

/* Drop both high-water marks to whatever is live now, so the next operation's
 * peak is that operation's and not the run's. */
void cmp_heap_mark(void);

/* Until called again with 0, every malloc() or calloc() of `n` bytes or more fails: an
 * out-of-memory path, forced. */
void cmp_heap_fail_at_least(size_t n);

/* Scratch the harness holds for itself - the framebuffer, the draw buffer, the
 * generated-document buffers - allocated OUTSIDE the account.
 *
 * Charging them would put a megabyte and a half of fixture in front of the
 * seventeen kilobytes being compared, which is exactly the shape of figure
 * this file exists to avoid. It is not freed and it is identical in every arm,
 * so nothing is lost by leaving it out; what is gained is that `live` and
 * `peak` are readable as the arm's own without anyone subtracting a baseline
 * in their head. */
void *cmp_heap_untracked(size_t n);
void *cmp_heap_untracked_zeroed(size_t n, size_t m);

/* From now on the nth request gets NULL (0: none); returns how many requests there were since the last call. */
long cmp_heap_fail_nth(long n);
