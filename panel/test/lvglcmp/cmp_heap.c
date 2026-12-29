/*
 * Peak heap, counted rather than sampled.
 *
 * `mallinfo2()` is a point sample: it says what is held at the moment you ask.
 * The number that sizes a product is a different one - the *peak during* an
 * operation, which on this renderer is genuinely higher than the endpoint,
 * because a render parses a whole document tree and frees the previous one, and
 * for a moment both exist. A sample taken after the operation cannot see that
 * and a sample taken during it would have to be lucky.
 *
 * So the allocator is wrapped instead. `-Wl,--wrap=malloc` and friends
 * redirect every call *in the objects this harness links* to the counters
 * below; a running total and a high-water mark are then exact, deterministic
 * and free.
 *
 * What that boundary includes and excludes, precisely, because it is the whole
 * value of the figure:
 *
 *  - INCLUDED: lumilang.c, luminode, the theme, and each arm's own allocations -
 *    everything compiled into this binary. On the target these are the ESP
 *    internal-DRAM heap.
 *  - EXCLUDED: LVGL. It is linked as a shared object, so its internal calls
 *    are not wrapped - including the one that allocates its own 96 KB pool.
 *    That is deliberate and it is the right split: the pool is measured by
 *    lv_mem_monitor() and reported separately, and counting it here would add
 *    a constant to both arms and hide the thing being compared.
 *  - EXCLUDED: glibc's own internals, which live in libc.so and are likewise
 *    unwrapped.
 *
 * The header is 16 bytes so that what is returned keeps malloc's alignment.
 * It is charged to neither arm: `bytes` is what the caller asked for.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cmp_heap.h"

/* cmp_peak.c's, where a binary counts LVGL's pool with this heap. */
void cmp_peak_sample(void) __attribute__((weak));
void cmp_peak_mark(void) __attribute__((weak));

void  *__real_malloc(size_t n);
void   __real_free(void *p);
void  *__real_realloc(void *p, size_t n);
void  *__real_calloc(size_t n, size_t m);

typedef struct { size_t size; size_t guard; } hdr_t;
#define GUARD ((size_t) 0x6c76676c636d7000ull)   /* "lvglcmp\0" */
#define LUMILANG ((size_t) 1)   /* in the guard's free low bit: a block lumilang_port_realloc() handed out */

static cmp_heap_t s_h, s_lumilang;

/* Whether this file handed `h` out, LumiLang's or not. */
static int ours(const hdr_t *h)
{
    return (h->guard & ~LUMILANG) == GUARD;
}

/* The one request a test has refused (cmp_heap_fail_nth). */
static long s_asks, s_fail_nth;

static int refused(void)
{
    return ++s_asks == s_fail_nth;
}

static void took(cmp_heap_t *account, size_t n)
{
    account->live += n;
    account->calls++;
    if (account->live > account->peak) account->peak = account->live;
    if (account == &s_h && cmp_peak_sample) cmp_peak_sample();
}

static size_t s_fail_at;   /* 0, or refuse every allocation this size or larger */

void cmp_heap_fail_at_least(size_t n)
{
    s_fail_at = n;
}

void *__wrap_malloc(size_t n)
{
    if (n > SIZE_MAX - sizeof(hdr_t) || (s_fail_at && n >= s_fail_at) || refused()) return NULL;
    hdr_t *h = __real_malloc(sizeof(hdr_t) + n);
    if (!h) return NULL;
    h->size = n;
    h->guard = GUARD;
    took(&s_h, n);
    return (void *) (h + 1);
}

void *__wrap_calloc(size_t n, size_t m)
{
    if (m && n > (SIZE_MAX - sizeof(hdr_t)) / m) return NULL;
    size_t want = n * m;
    if ((s_fail_at && want >= s_fail_at) || refused()) return NULL;
    hdr_t *h = __real_malloc(sizeof(hdr_t) + want);
    if (!h) return NULL;
    memset(h + 1, 0, want);
    h->size = want;
    h->guard = GUARD;
    took(&s_h, want);
    return (void *) (h + 1);
}

void __wrap_free(void *p)
{
    if (!p) return;
    hdr_t *h = (hdr_t *) p - 1;
    /* A block this harness did not hand out - anything that reached free()
     * from an unwrapped translation unit - is passed straight through rather
     * than decremented, because subtracting a size read out of somebody
     * else's memory is how an accounting bug becomes a crash. */
    if (!ours(h)) { __real_free(p); return; }
    s_h.live -= h->size;
    if (h->guard & LUMILANG) s_lumilang.live -= h->size;
    h->guard = 0;
    __real_free(h);
}

void *__wrap_realloc(void *p, size_t n)
{
    if (!p) return __wrap_malloc(n);
    hdr_t *h = (hdr_t *) p - 1;
    if (!ours(h)) return __real_realloc(p, n);
    if (n > SIZE_MAX - sizeof(hdr_t)) return NULL;
    size_t was = h->size, guard = h->guard;
    if (n > was && refused()) return NULL;
    hdr_t *nh = __real_realloc(h, sizeof(hdr_t) + n);
    if (!nh) return NULL;
    nh->size = n;
    nh->guard = guard;
    s_h.live -= was;
    took(&s_h, n);
    if (guard & LUMILANG) {
        s_lumilang.live -= was;
        took(&s_lumilang, n);
    }
    return (void *) (nh + 1);
}

void *cmp_heap_lumilang_realloc(void *p, size_t n)
{
    void *t = __wrap_realloc(p, n);
    hdr_t *h = t ? (hdr_t *) t - 1 : NULL;
    if (h && ours(h) && !(h->guard & LUMILANG)) {
        h->guard |= LUMILANG;
        took(&s_lumilang, n);
    }
    return t;
}

/* strdup is a libc function that returns a malloc'd block; wrapped so that
 * what it hands back carries a header like everything else. Unwrapped, its
 * result would reach __wrap_free() with no guard and be passed through - safe,
 * but silently outside the account. */
char *__wrap_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *o = __wrap_malloc(n);
    if (o) memcpy(o, s, n);
    return o;
}

void *cmp_heap_untracked(size_t n) { return __real_malloc(n); }

void *cmp_heap_untracked_zeroed(size_t n, size_t m)
{
    size_t want = n * m;
    void *p = __real_malloc(want);
    if (p) memset(p, 0, want);
    return p;
}

void cmp_heap_read(cmp_heap_t *out) { *out = s_h; }

void cmp_heap_read_lumilang(cmp_heap_t *out) { *out = s_lumilang; }

void cmp_heap_mark(void)
{
    s_h.peak = s_h.live;
    s_lumilang.peak = s_lumilang.live;
    if (cmp_peak_mark) cmp_peak_mark();
}

long cmp_heap_fail_nth(long n)
{
    long asked = s_asks;
    s_asks = 0;
    s_fail_nth = n;
    return asked;
}
