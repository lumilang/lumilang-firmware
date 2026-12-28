/*
 * The peak of the system heap and LVGL's pool TOGETHER. Two separate high-water marks cannot be added: they need not happen at
 * the same moment. LumiLang holds its document in the system heap and its widgets in the pool; a hand-written screen holds
 * nearly everything in the pool, so either figure alone favours one side.
 *
 * The system heap's allocations arrive through cmp_heap.c. LVGL is a shared object, so its two allocating entry points are
 * interposed: the program's lv_malloc_core() and lv_realloc_core() are the ones lv_mem.c calls, and each calls LVGL's own.
 *
 * Sampling walks the pool, which costs instructions, so it happens only with LVGLCMP_PEAK=1 (the suite's memory run, never its
 * instruction run). A block moved inside one realloc is counted once.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>

#include "lvgl.h"

#include "cmp_heap.h"
#include "cmp_peak.h"

static int s_on = -1;
static size_t s_peak;

static int on(void)
{
    if (s_on < 0) s_on = getenv("LVGLCMP_PEAK") != NULL;
    return s_on;
}

static void held_now(cmp_both_t *out)
{
    lv_mem_monitor_t monitor = {0};
    cmp_heap_t heap;
    if (lv_is_initialized()) lv_mem_monitor(&monitor);   /* before lv_init() there is no pool to walk */
    cmp_heap_read(&heap);
    out->heap = heap.live;
    out->pool = monitor.total_size - monitor.free_size;
    if (out->heap + out->pool > s_peak) s_peak = out->heap + out->pool;
}

void cmp_peak_sample(void)
{
    cmp_both_t now;
    if (lv_is_initialized() && on()) held_now(&now);
}

int cmp_peak_read(cmp_both_t *out)
{
    if (!on()) return 0;
    held_now(out);
    out->peak = s_peak;
    return 1;
}

void cmp_peak_mark(void)
{
    cmp_both_t now;
    s_peak = 0;
    if (on()) held_now(&now);
}

void *lv_malloc_core(size_t size)
{
    static void *(*real)(size_t);
    if (!real) *(void **) &real = dlsym(RTLD_NEXT, "lv_malloc_core");
    void *block = real(size);
    cmp_peak_sample();
    return block;
}

void *lv_realloc_core(void *old, size_t size)
{
    static void *(*real)(void *, size_t);
    if (!real) *(void **) &real = dlsym(RTLD_NEXT, "lv_realloc_core");
    void *block = real(old, size);
    cmp_peak_sample();
    return block;
}
