/* Rung 1 of the ladder: gcc's own -finstrument-functions, with the smallest
 * tracer that answers the question.
 *
 * gcc emits a call to __cyg_profile_func_enter() on entry to, and
 * __cyg_profile_func_exit() on return from, every function in a translation
 * unit compiled with -finstrument-functions - with the function's own address
 * and its call site. That is enough for exact call counts and for inclusive
 * and exclusive wall time, on unmodified source, with no packages installed.
 * It is rung 1 because it is the one that always works.
 *
 * What it costs, and how that is accounted for: two calls and two
 * clock_gettime()s per traced function call, which at these call counts is
 * the dominant term in the *timings*. The counts are exact regardless. The
 * timing bias is handled two ways, both reported in
 * ~/research/lumilang-host-profile.md: (a) --iters is run at two values and the
 * difference taken, so process start-up cancels; (b) the per-call overhead is
 * measured directly by tracer_selfcost() below and printed with the table, so
 * a function's exclusive time can be read as "n_calls * overhead" plus real
 * work. A function whose exclusive time is *below* the overhead line is a
 * function this rung cannot time - and saying which ones those are is more
 * useful than a number that pretends otherwise.
 *
 * Addresses, not names: resolving a name in the tracer would mean dladdr()
 * (which does not see static functions) or a symbol table walk at run time.
 * The addresses are dumped raw and report.py symbolises them with `nm`, which
 * does see statics - and most of lumilang.c is static.
 *
 * Every function here carries no_instrument_function so the tracer cannot
 * trace itself, which would not terminate.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>

#define NOINSTR __attribute__((no_instrument_function))

#define SLOTS   16384                  /* power of two, >> the ~700 functions */
#define MAXDEP  4096

struct slot {
    void    *fn;
    uint64_t calls;
    uint64_t incl_ns;                  /* only counted at the outermost frame */
    uint64_t excl_ns;
    uint32_t depth;                    /* live frames, for recursion */
};

static struct slot tab[SLOTS];
static struct {
    struct slot *s;
    uint64_t     t_in;
    uint64_t     child_ns;
} stk[MAXDEP];
static int      sp;
static int      overflowed;
static uint64_t n_events;

static NOINSTR uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t) t.tv_sec * 1000000000ull + (uint64_t) t.tv_nsec;
}

static NOINSTR struct slot *slot_for(void *fn)
{
    /* Fibonacci hash of the address; function addresses are 16-byte aligned
     * far more often than not, so the low bits are the wrong ones to key on. */
    size_t i = (size_t) ((((uintptr_t) fn) * 11400714819323198485ull) >> 40)
               & (SLOTS - 1);
    for (;;) {
        if (tab[i].fn == fn) return &tab[i];
        if (tab[i].fn == NULL) { tab[i].fn = fn; return &tab[i]; }
        i = (i + 1) & (SLOTS - 1);
    }
}

void NOINSTR __cyg_profile_func_enter(void *fn, void *call_site)
{
    (void) call_site;
    n_events++;
    if (sp >= MAXDEP) { overflowed = 1; sp++; return; }
    struct slot *s = slot_for(fn);
    s->calls++;
    s->depth++;
    stk[sp].s = s;
    stk[sp].child_ns = 0;
    stk[sp].t_in = now_ns();
    sp++;
}

void NOINSTR __cyg_profile_func_exit(void *fn, void *call_site)
{
    (void) fn; (void) call_site;
    if (sp <= 0) return;
    sp--;
    if (sp >= MAXDEP) return;
    uint64_t el = now_ns() - stk[sp].t_in;
    struct slot *s = stk[sp].s;
    s->excl_ns += el - stk[sp].child_ns;
    s->depth--;
    if (s->depth == 0) s->incl_ns += el;   /* recursion counted once */
    if (sp > 0) stk[sp - 1].child_ns += el;
}

/* What one traced call costs when the function does nothing. Measured with
 * the same two clock_gettime()s and the same hash probe the real path runs,
 * on a slot that is never anything else's. */
static NOINSTR double tracer_selfcost(void)
{
    static char marker;
    enum { N = 200000 };

    /* This calls the instrumentation N times on purpose, so it moves exactly
     * the counters the traced program moves: n_events, and - if the machine
     * were ever deep enough - overflowed and sp. Those counters are reported
     * as facts about the traced program, so the measurement must not appear
     * in them. Snapshot, measure, restore. Without this, `# events` includes
     * 200,000 events nothing under test ever caused, and a run that really
     * did overflow the stack could be un-flagged by a later self-cost pass
     * that did not. */
    uint64_t saved_events = n_events;
    int saved_overflowed = overflowed;
    int saved_sp = sp;

    uint64_t t0 = now_ns();
    for (int i = 0; i < N; i++) {
        __cyg_profile_func_enter(&marker, &marker);
        __cyg_profile_func_exit(&marker, &marker);
    }
    uint64_t t1 = now_ns();

    struct slot *s = slot_for(&marker);
    s->fn = NULL; s->calls = 0; s->incl_ns = s->excl_ns = 0; s->depth = 0;

    n_events = saved_events;
    overflowed = saved_overflowed;
    sp = saved_sp;

    return (double) (t1 - t0) / N;
}

static NOINSTR void dump(void)
{
    const char *path = getenv("LUMILANGPROF_TRACE");
    FILE *f = path ? fopen(path, "w") : stdout;
    if (!f) f = stdout;
    fprintf(f, "# -finstrument-functions trace\n");
    fprintf(f, "# selfcost_ns_per_call %.2f\n", tracer_selfcost());
    fprintf(f, "# events %llu  stack_overflow %d\n",
            (unsigned long long) n_events, overflowed);
    fprintf(f, "# addr calls incl_ns excl_ns\n");
    for (int i = 0; i < SLOTS; i++) {
        if (!tab[i].fn || !tab[i].calls) continue;
        fprintf(f, "%p %llu %llu %llu\n", tab[i].fn,
                (unsigned long long) tab[i].calls,
                (unsigned long long) tab[i].incl_ns,
                (unsigned long long) tab[i].excl_ns);
    }
    if (f != stdout) fclose(f);
}

__attribute__((constructor)) static NOINSTR void arm(void) { atexit(dump); }
