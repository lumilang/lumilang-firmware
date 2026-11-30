/*
 * The `wasm` capability, over WAMR's interpreter.
 *
 * Interpreter and not AOT, deliberately. AOT is several times faster and needs
 * memory the MMU will execute, which is the problem this whole approach was
 * chosen to avoid — the moment downloaded bytes have to land somewhere
 * executable, the relocation and W^X questions come straight back. An
 * interpreter never asks for that, so a module is data all the way down.
 *
 * Which interpreter is a Kconfig choice the component makes for us, and it
 * decides more than speed. WAMR has two: the classic one walks the bytecode
 * as shipped, and the fast one compiles each function into its own operand
 * layout at load time. The component defaults to fast, and every number in
 * this file was measured that way (CONFIG_WAMR_INTERP_FAST=y in the composed
 * set's sdkconfig). The difference that matters here is what the loader does
 * to the image. The classic loader rewrites bytecode in place - EXT_OP_BLOCK,
 * EXT_OP_GET_LOCAL_FAST, WASM_OP_DROP_64 are all written under
 * WASM_ENABLE_FAST_INTERP == 0 in wasm_loader.c - so it needs the image in
 * RAM, and this file used to copy every image at open for that reason. The
 * fast loader does not rewrite code, but it still writes: by default it
 * NUL-terminates every import and export name in place, one byte back over
 * the LEB length that precedes it (wasm_const_str_list_insert, "move string
 * 1 byte backward and then append '\0'"). The first attempt to load straight
 * from flash on the C3 died there, in b_memmove_s, with a store access
 * fault, which is at least a clean answer. LoadArgs.wasm_binary_freeable is
 * the switch that stops it: the loader then copies the names it needs into
 * its own list and clones the data segments instead of pointing at them, so
 * nothing refers to the image once load returns. Measured on the calculator
 * (8,589-byte image, 6,729 bytes of data) that turns a load costing 13,420
 * bytes of heap into one costing 11,912: the image copy goes, a clone of the
 * data segment stays. For a module whose bytes are mostly code the saving
 * is most of the image; for one that is mostly data it is the difference
 * between the image and its data. Under the classic interpreter the copy
 * comes back, because no flag stops that loader writing opcodes.
 *
 * Two things about WAMR's ESP-IDF port cost real time to find, and both are
 * absorbed here so that no plugin has to know about them:
 *
 * 1. os_self_thread() is pthread_self(), and IDF's pthread_self() asserts on
 *    a task it did not create. Calling into the runtime from app_main aborts
 *    with "Failed to find current thread ID!". So the runtime gets one worker
 *    thread created with pthread_create, and every entry point here marshals
 *    onto it. That also makes the runtime single-threaded by construction,
 *    which is the right default for something running untrusted modules.
 *
 * 2. The linear memory does not come through the allocator handed to
 *    wasm_runtime_full_init(). It goes through os_mmap(), which on ESP-IDF is
 *    heap_caps_malloc(), and the two disagree about its size: the bound the
 *    interpreter checks against is the module's memory rounded up to
 *    os_getpagesize() (4096 on this port), while the block actually allocated
 *    is the unrounded size (wasm_memory.c, wasm_allocate_linear_memory:
 *    map_size against *memory_data_size). For a 64 KiB memory the two agree.
 *    For the shrunk memory below they do not, and a module could read or
 *    write up to 4095 bytes past its own allocation without the runtime
 *    noticing. WASM_MEM_ALLOC_WITH_USAGE routes the linear memory through the
 *    allocator too, with the rounded size, which closes that gap and is also
 *    what lets every byte a module costs be attributed. The define is set for
 *    the whole build from CMakeLists.txt, next to the component that needs it.
 *
 * A third belongs with them now that entry points carry strings. A pointer
 * into a module's linear memory is not a pointer the host may keep: WAMR
 * relocates that buffer when the memory grows, and its own header warns that
 * module_malloc can trigger exactly that. So nothing here ever returns an
 * address inside a module. A document comes out as a copy; a verb goes in
 * through the module's own heap and is released before the call returns.
 *
 * Nothing here has run on hardware. It is measured and exercised under QEMU on
 * an ESP32-C3.
 */
/* @req PLG-12 */
/* @req PLG-16 */
/* @req PLG-38 */
#include "cap_wasm.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "wasm_export.h"

static const char *TAG = "cap.wasm";

/* WebAssembly's page, and therefore the size a linear memory takes when the
 * module's link line left the runtime nothing to shrink. It is a reporting
 * threshold here and not a limit: see do_open(). */
#define WASM_PAGE_BYTES 65536

/* Whether the loader needs a writable image: see the header comment. A build
 * that configures the classic interpreter gets the copy back. */
#ifndef CAP_WASM_COPY_IMAGE
#ifdef CONFIG_WAMR_INTERP_CLASSIC
#define CAP_WASM_COPY_IMAGE 1
#else
#define CAP_WASM_COPY_IMAGE 0
#endif
#endif

/* Whether the interpreter stack is per app or shared by all of them. The
 * runtime is single-threaded by construction, so at most one module executes
 * at any moment, and a stack per resident instance is a stack nobody is using
 * N-1 times over: 9,036 bytes for the calculator and 4,640 for wasm-add
 * with the 8 KiB and 4 KiB stacks they used to ask for, measured. So there
 * is one execution environment for the whole runtime,
 * sized for the largest stack any open app has asked for, and it is pointed
 * at the app being called. WAMR does the pointing itself, through the public
 * wasm_runtime_set_module_inst(), when a start function of one instance runs
 * on another instance's environment (execute_post_instantiate_functions in
 * wasm_runtime.c), so the pattern is the runtime's own. What that call does
 * not carry across is the module's auxiliary-stack bounds: the environment
 * remembers where the module's own stack lives in its linear memory and
 * refuses a stack pointer outside it (WASM_OP_SET_GLOBAL_AUX_STACK), and the
 * two fields are set once, at creation, from the module. They are struct
 * members and not API, which is why this file includes wasm_exec_env.h and
 * why the version of the component is pinned. Each app learns its bounds at
 * open - from its own exported globals when it has them, otherwise from an
 * environment that exists only long enough to be read - so an app that
 * cannot be given a stack fails at open rather than at its first call.
 *
 * Where an app's stack lives is public when the module says so. The loader
 * finds it from three globals (wasm_loader.c, "Resolve aux stack top
 * global"): the bottom is the initial value of __stack_pointer, the boundary
 * is __data_end rounded up to 16, and nothing at all is checked when
 * __heap_base and __data_end are not exported. A module linked with all three
 * exported - the link line every module in the repository now carries - lets
 * this file read the same numbers through wasm_runtime_get_export_global_inst
 * right after instantiation, before anything has moved the stack pointer.
 * One that exports less gets its bounds from an environment created at open
 * for long enough to be read, which is exact for any module and costs a
 * transient allocation of its stack size; with nine instances resident that
 * transient is what decided whether a tenth opened, so exporting the
 * pointer is worth the four bytes of export name.
 *
 * Two policies were measured on the way here. Creating the environment at
 * every call cost 600 us per call (340 us -> 914 us for add) and, with
 * eleven instances resident, left four of them uncallable because the heap
 * no longer had a hole the size of their stack. Keeping one environment and
 * moving it between apps by destroy-and-create had the same second problem.
 * Sharing one that only ever grows has neither: the stack is allocated once,
 * before the instances that would have fragmented around it, and released
 * when the last app closes so that a closed runtime costs what it did before
 * the first open. */
#ifndef CAP_WASM_ENV_SHARED
#define CAP_WASM_ENV_SHARED 1
#endif
#if CAP_WASM_ENV_SHARED
#include "wasm_exec_env.h"   /* WASMExecEnv's aux_stack_bottom/boundary */
#endif

struct cap_wasm_app {
    wasm_module_t      module;
    wasm_module_inst_t inst;
    wasm_exec_env_t    env;      /* its own, or NULL when the shared one serves */
    uint32_t           stack;
    uintptr_t          aux_bottom, aux_boundary;   /* where its stack lives */
    uint8_t           *image;    /* our writable copy, or NULL when loaded from flash */
    char              *text;     /* the last document copied out, ours to free */
    uint32_t           text_cap;
    bool               faulted;
    /* PLG-38: native resources a capability opened on this app's behalf,
     * released by release_resources() - see cap_wasm.h's own comment on
     * cap_wasm_track() for why there are exactly two slots. */
    struct {
        void                *resource;
        cap_wasm_release_fn  release;
    } res[CAP_WASM_MAX_RESOURCES];
};

/* ---- the worker ------------------------------------------------------- */

/* The interpreter needs room; a module that recurses is a module that lands on
 * whatever is below this stack. 12 KiB is what the phase-1 module needs with
 * headroom, not a measured ceiling for anything larger. */
#define WORKER_STACK 12288

static SemaphoreHandle_t s_job, s_done, s_lock;
static void (*s_fn)(void *);
static void *s_arg;
static bool s_up;
static bool s_worker_up;    /* under s_lock: a worker thread exists */
static unsigned s_modules;  /* open modules, counted on the worker; with none after a job, the worker ends */

/* The plug runtime's stack watch, when the image links it (a cap does not depend on plug). @req DEV-54 */
extern void plug_stack_watch(const char *label, void *task, uint32_t size) __attribute__((weak));
extern void plug_stack_unwatch(void *task) __attribute__((weak));

static void *worker(void *unused)
{
    (void) unused;
    void *self = xTaskGetCurrentTaskHandle();
    if (plug_stack_watch) {
        plug_stack_watch("wasm", self, WORKER_STACK);
    }
    for (;;) {
        xSemaphoreTake(s_job, portMAX_DELAY);
        s_fn(s_arg);
        if (s_modules == 0) {
            break;
        }
        xSemaphoreGive(s_done);
    }
    if (plug_stack_unwatch) {
        plug_stack_unwatch(self);
    }
    s_worker_up = false;
    xSemaphoreGive(s_done);   /* last: nothing of this thread is touched after it */
    return NULL;
}

/* Under s_lock. @req DEV-54: the worker exists only while a module is open, or a call is on its way to it. */
static bool worker_start(void)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, WORKER_STACK);
    pthread_t tid;
    int err = pthread_create(&tid, &attr, worker, NULL);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        ESP_LOGE(TAG, "no worker thread (%d)", err);
        return false;
    }
    pthread_detach(tid);
    s_worker_up = true;
    return true;
}

/* False when no worker could start: the job did not run. */
static bool on_worker(void (*job)(void *), void *context)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ran = s_worker_up || worker_start();
    if (ran) {
        s_fn = job;
        s_arg = context;
        xSemaphoreGive(s_job);
        xSemaphoreTake(s_done, portMAX_DELAY);
    }
    xSemaphoreGive(s_lock);
    return ran;
}

/* ---- the allocator ---------------------------------------------------- */

/* Everything the runtime allocates comes through here, and is counted on the
 * way in and the way out. The count is the block the heap actually handed
 * over (heap_caps_get_allocated_size), not the size that was asked for, so
 * that it agrees with esp_get_free_heap_size() rather than under-reporting
 * by the allocator's rounding. Two counters, because the question "what does
 * a module cost" has two halves: the runtime's own structures, and the linear
 * memory - and WAMR tells the two apart on every call once
 * WASM_MEM_ALLOC_WITH_USAGE is on.
 *
 * The linear memory is handed out 8-byte aligned because WAMR's own mmap
 * shim on this port goes to some trouble to make it so; the interpreter does
 * not need it on the C3, but the assumption is in wasm_memory.c and it is
 * cheaper to honour than to argue with. */
static size_t s_live_runtime;   /* bytes held by the runtime's structures */
static size_t s_live_linmem;    /* bytes held as linear memory */

/* Where a linear memory goes. On a board with PSRAM it goes there: it is the
 * one allocation the interpreter only ever reads and writes as bytes, it is
 * the largest thing a module owns, and internal RAM is what LVGL's buffers
 * and every other component compete for. The runtime's own structures stay
 * internal - they hold function pointers and are walked on every call, and
 * the cache miss would land in the call latency. If PSRAM is full the memory
 * falls back to internal rather than failing, so a module still opens; it
 * just costs what it costs on a C3. This branch is only compiled in on a
 * chip that has the option (an S3 with CONFIG_SPIRAM), so the C3 path is
 * byte-for-byte the one measured below. It has been built for the S3 and not
 * measured: QEMU's S3 has no PSRAM to put anything in. */
static void *linmem_alloc(unsigned int n)
{
#ifdef CONFIG_SPIRAM
    void *p = heap_caps_aligned_alloc(8, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        return p;
    }
#endif
    return heap_caps_aligned_alloc(8, n, MALLOC_CAP_8BIT);
}

static void *acct_malloc(mem_alloc_usage_t usage, unsigned int n)
{
    void *p = usage == Alloc_For_LinearMemory ? linmem_alloc(n) : malloc(n);
    if (p) {
        size_t got = heap_caps_get_allocated_size(p);
        if (usage == Alloc_For_LinearMemory) {
            s_live_linmem += got;
        } else {
            s_live_runtime += got;
        }
    }
    return p;
}

static void *acct_realloc(mem_alloc_usage_t usage, void *p, unsigned int n)
{
    size_t had = p ? heap_caps_get_allocated_size(p) : 0;
    /* A linear memory only grows through here, and none of the modules this
     * capability runs can grow one (the shrunk-memory path below refuses a
     * module that could). Plain realloc is enough for what remains. */
    void *q = realloc(p, n);
    if (q) {
        size_t got = heap_caps_get_allocated_size(q);
        if (usage == Alloc_For_LinearMemory) {
            s_live_linmem += got - had;
        } else {
            s_live_runtime += got - had;
        }
    }
    return q;
}

static void acct_free(mem_alloc_usage_t usage, void *p)
{
    if (p) {
        size_t had = heap_caps_get_allocated_size(p);
        if (usage == Alloc_For_LinearMemory) {
            s_live_linmem -= had;
        } else {
            s_live_runtime -= had;
        }
    }
    free(p);
}

/* ---- imports ---------------------------------------------------------- */

/* WAMR reads a registered table itself, never a copy: it lives on the heap until it is unregistered. */
static NativeSymbol *s_natives;

/* The verb being delivered, for the length of one call into a module.
 *
 * A file static rather than a field on the app because the runtime is
 * single-threaded by construction - one worker, every entry point marshalled
 * onto it - so there is exactly one call in flight. If that ever stops being
 * true this is the first thing that breaks, which is why it is said here.
 */
static const char *s_pending;

/* The app whose export is executing right now, for the same one-call-in-flight
 * reason s_pending exists: cap_wasm_current_app(). Set by do_call()/do_typed()
 * around the one call WAMR is making, cleared after - a host function that
 * opens a resource reads it to know which app to track it against. */
static cap_wasm_app_t *s_current_app;

/* The environment that call is running on, for the same one-call-in-flight
 * reason. A host function is handed no runtime handle by design (cap_wasm.h's
 * imports comment), so when it asks this capability to suspend the module -
 * cap_wasm_suspend() - this is how the module's own asyncify_start_unwind is
 * reached without the handle ever crossing the boundary. @req PLG-64 */
static wasm_exec_env_t s_call_env;

/* cap_wasm_text(buf, cap) -> length. The one import every module gets whether
 * it asked or not, because it is how a string travels inwards.
 *
 * The module supplies the buffer and its size; WAMR's `*~` signature checks
 * both against the module's own memory before this runs, so `buf` is either
 * inside the module or this is not reached. That is the whole reason the host
 * does not allocate here. It used to: cap_wasm_call_with_text() called
 * wasm_runtime_module_malloc() to place the verb in the module's heap, which
 * needed the module to have a heap, and WAMR puts an app heap in pages *above*
 * the initial linear memory rather than inside it - so a one-page module was
 * refused with "init app heap failed", and a module big enough to have room
 * was refused with "allocate linear memory failed" because 128 KiB of
 * contiguous internal RAM is not there on a C3 once LVGL has its buffers.
 * Letting the module own the buffer removes the heap, removes both failures,
 * and removes the hazard WAMR's own header warns about - module_malloc can
 * grow a memory, and growing a memory moves it. */
static int32_t h_text(wasm_exec_env_t env, char *buf, uint32_t cap)
{
    (void) env;
    if (!s_pending || !buf || cap == 0) {
        return 0;
    }
    size_t n = strlen(s_pending);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(buf, s_pending, n);
    buf[n] = '\0';
    return (int32_t) n;
}

static void h_v(wasm_exec_env_t env)
{
    cap_wasm_host_v_fn f = (cap_wasm_host_v_fn) wasm_runtime_get_function_attachment(env);
    if (f) {
        f();
    }
}

/* `$` in the signature is WAMR checking the string against the module's own
 * memory before we are reached, so `s` is either inside the module or NULL.
 * There is no arithmetic on it here and there must not be. */
static void h_s(wasm_exec_env_t env, const char *s)
{
    cap_wasm_host_s_fn f = (cap_wasm_host_s_fn) wasm_runtime_get_function_attachment(env);
    if (f) {
        f(s ? s : "");
    }
}

/* The three value-returning shapes PLG-38 adds. Each is the same trampoline
 * pattern as h_v/h_s above - look the caller's function up in the
 * attachment, call it, and this time hand the i32 it returns straight back
 * to the module - so a capability call can answer with a status, a handle or
 * a result rather than only ever succeeding silently. */
static int32_t h_i(wasm_exec_env_t env)
{
    cap_wasm_host_i_fn f = (cap_wasm_host_i_fn) wasm_runtime_get_function_attachment(env);
    return f ? f() : 0;
}

/* Same string bound-check as h_s; the module owns `s` and there is no
 * arithmetic on it here either. */
static int32_t h_si(wasm_exec_env_t env, const char *s)
{
    cap_wasm_host_si_fn f = (cap_wasm_host_si_fn) wasm_runtime_get_function_attachment(env);
    return f ? f(s ? s : "") : 0;
}

/* h_text's own shape, reused per named verb instead of the one universal
 * "pending text" import: `buf` is checked against the module's memory by
 * WAMR's `*~` signature before this runs, exactly as it is for
 * cap_wasm_text, so the attachment fills a buffer it never held a pointer
 * into beyond this one call and this trampoline never allocates. */
static int32_t h_buf(wasm_exec_env_t env, char *buf, uint32_t cap)
{
    cap_wasm_host_buf_fn f = (cap_wasm_host_buf_fn) wasm_runtime_get_function_attachment(env);
    if (!f || !buf || cap == 0) {
        return 0;
    }
    return f(buf, cap);
}

/* Past CAP_WASM_MAX_HOSTS, name it once rather than on every call - a
 * design-discipline signal, not a fault, so it does not want repeating. */
static bool s_hosts_warned;

/* One slot filled from `entry`'s own kind; false for a NULL name/fn or a
 * kind not among the five cap_wasm_host_t supports. Split out of
 * cap_wasm_host() so the switch's five cases - inherent to the shapes, not
 * to the allocate/register/replace sequence around it - are not charged
 * against that function's own complexity. */
static bool fill_native(NativeSymbol *slot, const cap_wasm_host_t *entry)
{
    if (!entry->name || !entry->fn) {
        return false;
    }
    slot->symbol     = entry->name;
    slot->attachment = entry->fn;
    /* The shape, with PLG-64's CAP_WASM_BLOCKS taken off: whether a verb
     * waits is read by the build, not here, and a table entry that says so
     * must still resolve to one of the five. @req PLG-64 */
    switch (CAP_WASM_HOST_SHAPE(entry->kind)) {
    case CAP_WASM_HOST_V:
        slot->func_ptr = (void *) h_v;
        slot->signature = "()";
        return true;
    case CAP_WASM_HOST_S:
        slot->func_ptr = (void *) h_s;
        slot->signature = "($)";
        return true;
    case CAP_WASM_HOST_I:
        slot->func_ptr = (void *) h_i;
        slot->signature = "()i";
        return true;
    case CAP_WASM_HOST_SI:
        slot->func_ptr = (void *) h_si;
        slot->signature = "($)i";
        return true;
    case CAP_WASM_HOST_BUF:
        slot->func_ptr = (void *) h_buf;
        slot->signature = "(*~)i";
        return true;
    default:
        return false;
    }
}

/* n + 1 slots from `tab`, the last one always cap_wasm_text; false (leaving
 * `fresh` to its caller to free) on the first entry fill_native() refuses. */
static bool fill_natives(NativeSymbol *fresh, const cap_wasm_host_t *tab, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!fill_native(&fresh[i], &tab[i])) {
            return false;
        }
    }
    fresh[n].symbol     = "cap_wasm_text";
    fresh[n].func_ptr   = (void *) h_text;
    fresh[n].signature  = "(*~)i";
    fresh[n].attachment = NULL;
    return true;
}

esp_err_t cap_wasm_host(const cap_wasm_host_t *tab, size_t n)
{
    if (!tab) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The only hard bound left: n + 1 has to fit the uint32_t
     * wasm_runtime_register_natives() takes, which is tighter on every
     * target this builds for than the size_t allocation below. Nothing
     * plausible reaches it - CAP_WASM_MAX_HOSTS logs a warning at 64 - but a
     * table so large it wraps refuses instead of allocating something
     * smaller than it asked for. */
    if (n > UINT32_MAX - 1) {
        return ESP_ERR_INVALID_ARG;
    }
    if (n > CAP_WASM_MAX_HOSTS && !s_hosts_warned) {
        s_hosts_warned = true;
        ESP_LOGW(TAG, "an import table asks for %u host verb(s) (first "
                 "'%s'), over the %u CAP_WASM_MAX_HOSTS design threshold. "
                 "Not refused - see cap_wasm.h - but a table this size is "
                 "worth a second look.", (unsigned) n, tab[0].name ? tab[0].name : "?",
                 (unsigned) CAP_WASM_MAX_HOSTS);
    }
    if (cap_wasm_up() != ESP_OK) {
        return ESP_FAIL;
    }
    /* Sized to exactly what this call asks for - n entries plus the one
     * cap_wasm_text below - not to a fixed ceiling every image paid for
     * regardless of use. */
    NativeSymbol *fresh = calloc(n + 1, sizeof(*fresh));
    if (!fresh) {
        return ESP_ERR_NO_MEM;
    }
    if (!fill_natives(fresh, tab, n)) {
        free(fresh);
        return ESP_ERR_INVALID_ARG;
    }
    size_t total = n + 1;
    /* "env" is the module name clang gives an undeclared import, so a module
     * writes `extern void plug_refresh(const char *);` and nothing else. */
    /* The worker reads the registered tables while it loads a module: they change only while it runs no job. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool registered = wasm_runtime_register_natives("env", fresh, (uint32_t) total);
    if (registered) {
        wasm_runtime_unregister_natives("env", s_natives);
        free(s_natives);
        s_natives = fresh;
    }
    xSemaphoreGive(s_lock);
    if (!registered) {
        ESP_LOGE(TAG, "the runtime refused the import table");
        free(fresh);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "%u host imports published (%u asked for, plus cap_wasm_text)",
             (unsigned) total, (unsigned) n);
    return ESP_OK;
}

esp_err_t cap_wasm_up(void)
{
    if (s_up) {
        return ESP_OK;
    }
    s_job = xSemaphoreCreateBinary();
    s_done = xSemaphoreCreateBinary();
    s_lock = xSemaphoreCreateMutex();
    if (!s_job || !s_done || !s_lock) {
        return ESP_ERR_NO_MEM;
    }

    /* The system allocator rather than a fixed pool, so that what a module
     * costs shows up in esp_get_free_heap_size() and can be measured. A
     * bounded arena is the safer production answer — a module asking for more
     * than it should would then fail inside its own region instead of taking
     * the display's draw buffer with it — but a pool hides exactly the numbers
     * this phase exists to learn. Recorded under PLG-12 rather than built. */
    RuntimeInitArgs args;
    memset(&args, 0, sizeof(args));
    args.mem_alloc_type = Alloc_With_Allocator;
    args.mem_alloc_option.allocator.malloc_func = (void *) acct_malloc;
    args.mem_alloc_option.allocator.realloc_func = (void *) acct_realloc;
    args.mem_alloc_option.allocator.free_func = (void *) acct_free;

    if (!wasm_runtime_full_init(&args)) {
        ESP_LOGE(TAG, "the runtime would not initialise");
        return ESP_FAIL;
    }

    s_up = true;
    ESP_LOGI(TAG, "runtime up (interpreter, system allocator, a worker while a module is open)");
    return ESP_OK;
}

/* ---- the shared execution environment --------------------------------- */

#if CAP_WASM_ENV_SHARED
static wasm_exec_env_t s_env;
static uint32_t        s_env_stack;
static unsigned        s_open;      /* apps open; the env goes with the last */

static void env_drop(void)
{
    if (s_env) {
        wasm_runtime_destroy_exec_env(s_env);
        s_env = NULL;
        s_env_stack = 0;
    }
}

static bool global_i32(wasm_module_inst_t inst, const char *name, uint32_t *out)
{
    wasm_global_inst_t g;
    if (!wasm_runtime_get_export_global_inst(inst, name, &g)
        || g.kind != WASM_I32 || !g.global_data) {
        return false;
    }
    *out = *(const uint32_t *) g.global_data;
    return true;
}

/* The bounds the interpreter will hold this app's stack pointer to: see
 * CAP_WASM_ENV_SHARED for where they come from and why there are two ways. */
static bool aux_bounds(cap_wasm_app_t *app)
{
    uint32_t sp, data_end, heap_base;
    if (global_i32(app->inst, "__stack_pointer", &sp)
        && global_i32(app->inst, "__data_end", &data_end)
        && global_i32(app->inst, "__heap_base", &heap_base)
        && data_end <= heap_base && sp <= heap_base) {
        data_end = (data_end + 15) & ~15u;
        app->aux_bottom = sp;
        app->aux_boundary = sp > data_end ? data_end : 0;
        return true;
    }
    wasm_exec_env_t probe = wasm_runtime_create_exec_env(app->inst, app->stack);
    if (!probe) {
        return false;
    }
    app->aux_bottom = probe->aux_stack_bottom;
    app->aux_boundary = probe->aux_stack_boundary;
    wasm_runtime_destroy_exec_env(probe);
    return true;
}
#endif

/* ---- open ------------------------------------------------------------- */

typedef struct {
    const uint8_t *module;
    size_t         len;
    uint32_t       stack;
    uint32_t       heap;
    cap_wasm_app_t *out;
} open_job_t;

/* One line per open, with the cost split three ways and timed, because "an
 * instance is 77 KB" was the number that started this and it turned out to be
 * four different numbers with four different remedies. `heap` is what
 * esp_get_free_heap_size() lost across each step and is the figure that
 * matters; `rt` and `lin` are the runtime-structure and linear-memory bytes
 * the allocator counted inside it, so what is left over is whatever bypassed
 * the allocator. Printed rather than asserted, like every other @@ line. */
typedef struct {
    size_t heap, rt, lin;
    int64_t us;
} mark_t;

static mark_t mark(void)
{
    mark_t m = { esp_get_free_heap_size(), s_live_runtime, s_live_linmem,
                 esp_timer_get_time() };
    return m;
}

static void report_open(size_t len, const mark_t *t0, const mark_t *t1,
                        const mark_t *t2, const mark_t *t3)
{
    /* Linear memory actually allocated for this instantiate, against
     * WASM_PAGE_BYTES: the same comparison the "did not shrink" warning
     * above makes, carried here too as machine-readable fields so a caller
     * (a test, a log scraper, the module host's own report) can read the
     * verdict without parsing a log message. `shrunk` is true when the
     * module's own link line left it smaller than a whole page. */
    unsigned linmem = (unsigned) (t2->lin - t1->lin);
    printf("@@WASMOPEN {\"module\":%u,"
           "\"load\":{\"heap\":%d,\"rt\":%d,\"us\":%d},"
           "\"inst\":{\"heap\":%d,\"rt\":%d,\"lin\":%d,\"us\":%d},"
           "\"env\":{\"heap\":%d,\"rt\":%d,\"us\":%d},"
           "\"total\":%d,\"linmem\":%u,\"shrunk\":%s}\n",
           (unsigned) len,
           (int) (t0->heap - t1->heap), (int) (t1->rt - t0->rt), (int) (t1->us - t0->us),
           (int) (t1->heap - t2->heap), (int) (t2->rt - t1->rt), (int) linmem,
           (int) (t2->us - t1->us),
           (int) (t2->heap - t3->heap), (int) (t3->rt - t2->rt), (int) (t3->us - t2->us),
           (int) (t0->heap - t3->heap),
           linmem, linmem < WASM_PAGE_BYTES ? "true" : "false");
}

/* The eight bytes of header a WebAssembly module starts with - checked
 * before anything is allocated, and, since cap_wasm_quiesce() (@req PLG-50)
 * only guarantees no *other* worker job is running, checked from do_open()
 * rather than cap_wasm_open() before this job was even queued: a caller
 * elsewhere freeing a buffer the instant cap_wasm_quiesce() returns must be
 * able to trust that nothing touches `module` before that wait actually
 * started. WAMR checks the magic too and answers "magic header not
 * detected"; what this adds is a refusal that names what it was actually
 * handed, which stops mattering the day the bytes are a linker's and
 * starts mattering the day they are a caller's. */
static bool bad_header(const uint8_t *module, size_t len)
{
    static const uint8_t HEADER[8] = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    if (module && len >= sizeof(HEADER) && !memcmp(module, HEADER, sizeof(HEADER))) {
        return false;
    }
    if (module && len >= 4) {
        ESP_LOGE(TAG, "not a WebAssembly module: %u bytes starting "
                 "%02x %02x %02x %02x", (unsigned) len,
                 module[0], module[1], module[2], module[3]);
    } else {
        ESP_LOGE(TAG, "not a WebAssembly module: %u bytes at %p",
                 (unsigned) len, (const void *) module);
    }
    return true;
}

static void do_open(void *arg)
{
    open_job_t *j = arg;
    if (bad_header(j->module, j->len)) {
        return;                              /* j->out stays NULL */
    }
    char err[128] = {0};
    mark_t t0, t1, t2, t3;
    cap_wasm_app_t *app = calloc(1, sizeof(*app));
    if (!app) { return; }
    app->stack = j->stack;
    t0 = mark();
#if CAP_WASM_COPY_IMAGE
    /* The copy is bytes the interpreter reads, so it can live in PSRAM on
     * the same terms as a linear memory; the classic interpreter is the only
     * build that makes one, and this port does not. */
#ifdef CONFIG_SPIRAM
    app->image = heap_caps_malloc(j->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!app->image) {
        app->image = malloc(j->len);
    }
#else
    app->image = malloc(j->len);
#endif
    if (!app->image) {
        free(app);
        return;
    }
    memcpy(app->image, j->module, j->len);
    app->module = wasm_runtime_load(app->image, (uint32_t) j->len, err, sizeof(err));
#else
    /* Straight from flash. wasm_binary_freeable is the promise that makes it
     * legal - see the header - and the cast is because the loader's signature
     * is written for the interpreter that does write through it. */
    LoadArgs la;
    memset(&la, 0, sizeof(la));
    la.name = "";
    la.wasm_binary_freeable = true;
    app->module = wasm_runtime_load_ex((uint8_t *) j->module, (uint32_t) j->len,
                                       &la, err, sizeof(err));
#endif
    if (!app->module) {
        ESP_LOGE(TAG, "load: %s", err);
        free(app->image);
        free(app);
        return;
    }
    t1 = mark();
    app->inst = wasm_runtime_instantiate(app->module, j->stack, j->heap,
                                         err, sizeof(err));
    if (!app->inst) {
        ESP_LOGE(TAG, "instantiate: %s", err);
        wasm_runtime_unload(app->module);
        free(app->image);
        free(app);
        return;
    }
    t2 = mark();
    /* Whether the module was linked so that its page is a declaration rather
     * than an allocation, said out loud at the one moment the exact number
     * exists. plugin/wasmcheck.py is a build-time gate and cannot see bytes
     * that did not come through a build here; porting its opcode scan to the
     * device would be real flash to buy a diagnosis whoever handed these bytes
     * over already has. So this reports instead of validating: the penalty for
     * getting the link line wrong is 53 KiB more than the module's neighbour,
     * once, and the message names what would have to change (BIZ-2). */
    if (t2.lin - t1.lin >= WASM_PAGE_BYTES) {
        ESP_LOGW(TAG, "this module holds %u B of linear memory for a %u B "
                 "module. Link with --max-memory equal to --initial-memory; "
                 "plugin/wasmcheck.py names the exports.",
                 (unsigned) (t2.lin - t1.lin), (unsigned) j->len);
    }
#if CAP_WASM_ENV_SHARED
    if (!aux_bounds(app)) {
        ESP_LOGE(TAG, "no execution environment (%u bytes of stack)",
                 (unsigned) j->stack);
        wasm_runtime_deinstantiate(app->inst);
        wasm_runtime_unload(app->module);
        free(app->image);
        free(app);
        return;
    }
    s_open++;
#else
    app->env = wasm_runtime_create_exec_env(app->inst, j->stack);
    if (!app->env) {
        ESP_LOGE(TAG, "no execution environment");
        wasm_runtime_deinstantiate(app->inst);
        wasm_runtime_unload(app->module);
        free(app->image);
        free(app);
        return;
    }
#endif
    t3 = mark();
    report_open(j->len, &t0, &t1, &t2, &t3);
    j->out = app;
    s_modules++;
}

cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes)
{
    /* Every real touch of `module` - the header check included - happens in
     * do_open(), on the worker, under the same lock cap_wasm_quiesce()
     * waits on. Nothing here may read `*module`. */
    if (cap_wasm_up() != ESP_OK) {
        return NULL;
    }
    open_job_t j = { module, len, stack_bytes, heap_bytes, NULL };
    on_worker(do_open, &j);
    return j.out;
}

/* ---- calling ---------------------------------------------------------- */

bool cap_wasm_faulted(const cap_wasm_app_t *app)
{
    return app ? app->faulted : true;
}

/* ---- resources (PLG-38) ------------------------------------------------ */

esp_err_t cap_wasm_track(cap_wasm_app_t *app, void *resource,
                         cap_wasm_release_fn release)
{
    if (!app || !release) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < CAP_WASM_MAX_RESOURCES; i++) {
        if (!app->res[i].release) {
            app->res[i].resource = resource;
            app->res[i].release = release;
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

void cap_wasm_untrack(cap_wasm_app_t *app, void *resource)
{
    if (!app) {
        return;
    }
    for (int i = 0; i < CAP_WASM_MAX_RESOURCES; i++) {
        if (app->res[i].release && app->res[i].resource == resource) {
            app->res[i].release = NULL;
            app->res[i].resource = NULL;
            return;
        }
    }
}

cap_wasm_app_t *cap_wasm_current_app(void)
{
    return s_current_app;
}

/* ---- suspending a module --------------------------------------------- */
/*
 * @req PLG-64. cap_wasm.h carries the argument for why these two exist at all
 * and nothing else here repeats it. What is local to this file:
 *
 * Both are called from inside a host function, which is already running on the
 * worker - so neither may go through on_worker(), which takes s_lock and would
 * deadlock against the call it is nested inside. They call WAMR directly on
 * the environment the call in flight is using, which is what makes them
 * reentrant and what makes them this file's business rather than a shim's.
 *
 * A failure here is reported and swallowed rather than raised: the caller is a
 * capability verb part-way through declining to answer, and the honest result
 * of "this module cannot suspend" is that the verb answers synchronously with
 * whatever it has. An exception left on the instance would instead surface as
 * a trap in the export the module is half-way through, blaming the plugin for
 * a build argument.
 */
static bool call_here(const char *fn, uint32_t argc, uint32_t *argv)
{
    if (!s_current_app || !s_call_env) {
        ESP_LOGE(TAG, "%s outside a module call; there is nothing to suspend", fn);
        return false;
    }
    wasm_function_inst_t f = wasm_runtime_lookup_function(s_current_app->inst, fn);
    if (!f) {
        ESP_LOGE(TAG, "the module exports no '%s': it was built without "
                      "--asyncify, so it cannot suspend and this verb has to "
                      "answer now", fn);
        return false;
    }
    if (!wasm_runtime_call_wasm(s_call_env, f, argc, argv)) {
        const char *ex = wasm_runtime_get_exception(s_current_app->inst);
        ESP_LOGE(TAG, "%s trapped: %s", fn, ex ? ex : "(no exception recorded)");
        wasm_runtime_clear_exception(s_current_app->inst);
        return false;
    }
    return true;
}

bool cap_wasm_suspend(uint32_t data_addr)
{
    uint32_t argv[1] = { data_addr };
    return call_here("asyncify_start_unwind", 1, argv);
}

bool cap_wasm_resumed(void)
{
    return call_here("asyncify_stop_rewind", 0, NULL);
}

/* One place decides a resource outlives its app - the same discipline fault()
 * below already uses for whether the app itself is finished. Called from
 * fault() the instant a trap says the module cannot be trusted to release
 * anything itself, and from do_close() on the ordinary path, so a resource a
 * module forgot - or never got the chance - to release is still released
 * either way. Cleared before release() runs so a release() that reenters
 * cap_wasm (unlikely, not trusted) cannot double-release. */
static void release_resources(cap_wasm_app_t *app)
{
    for (int i = 0; i < CAP_WASM_MAX_RESOURCES; i++) {
        cap_wasm_release_fn fn = app->res[i].release;
        if (!fn) {
            continue;
        }
        void *resource = app->res[i].resource;
        app->res[i].release = NULL;
        app->res[i].resource = NULL;
        fn(resource);
    }
}

/* One place decides that an app is finished, so that every entry point agrees
 * about it. The exception is cleared off the instance because leaving it set
 * makes WAMR refuse the teardown path too, and this app is going to be closed
 * — but the flag stays, so nothing calls into it again in the meantime. */
static void fault(cap_wasm_app_t *app, const char *fn)
{
    const char *ex = wasm_runtime_get_exception(app->inst);
    ESP_LOGE(TAG, "%s trapped: %s — the app is finished, the panel is not",
             fn, ex ? ex : "(no exception recorded)");
    app->faulted = true;
    wasm_runtime_clear_exception(app->inst);
    /* PLG-16 extended from a screen to a resource: a module that faulted
     * cannot be asked to close what it opened, so this closes it instead. */
    release_resources(app);
#if CAP_WASM_ENV_SHARED
    /* A trap unwinds the interpreter's frames, but the environment that held
     * them is shared with every other app; starting the next call from a
     * fresh one costs a malloc once per fault and removes the question. */
    env_drop();
#endif
}

/* The execution environment for this call. Shared, it is grown to the app's
 * stack if it has to be and pointed at the app; per app, it is the one
 * created at open. Either way every call goes through here. */
static wasm_exec_env_t env_enter(cap_wasm_app_t *app)
{
#if CAP_WASM_ENV_SHARED
    if (!s_env || s_env_stack < app->stack) {
        env_drop();
        s_env = wasm_runtime_create_exec_env(app->inst, app->stack);
        if (!s_env) {
            ESP_LOGE(TAG, "no execution environment (%u bytes of stack)",
                     (unsigned) app->stack);
            return NULL;
        }
        s_env_stack = app->stack;
    }
    wasm_runtime_set_module_inst(s_env, app->inst);
    s_env->aux_stack_bottom = app->aux_bottom;
    s_env->aux_stack_boundary = app->aux_boundary;
    return s_env;
#else
    return app->env;
#endif
}

typedef struct {
    cap_wasm_app_t *app;
    const char     *fn;
    uint32_t        argv[2];
    bool            ok;
} call_job_t;

static void do_call(void *arg)
{
    call_job_t *j = arg;
    wasm_function_inst_t f = wasm_runtime_lookup_function(j->app->inst, j->fn);
    if (!f) {
        ESP_LOGE(TAG, "the module exports no '%s'", j->fn);
        return;
    }
    wasm_exec_env_t env = env_enter(j->app);
    if (!env) {
        return;
    }
    s_current_app = j->app;
    s_call_env = env;
    if (!wasm_runtime_call_wasm(env, f, 2, j->argv)) {
        fault(j->app, j->fn);
    } else {
        j->ok = true;
    }
    s_current_app = NULL;
    s_call_env = NULL;
}

int32_t cap_wasm_call_i32(cap_wasm_app_t *app, const char *fn,
                          int32_t a, int32_t b, bool *ok)
{
    if (ok) {
        *ok = false;
    }
    if (!app || app->faulted) {
        return 0;
    }
    call_job_t j = { app, fn, { (uint32_t) a, (uint32_t) b }, false };
    on_worker(do_call, &j);
    if (ok) {
        *ok = j.ok;
    }
    return j.ok ? (int32_t) j.argv[0] : 0;
}

/* The typed calls share one job, because what differs between them is only how
 * many results WAMR is asked for and what is done with them. */
typedef struct {
    cap_wasm_app_t *app;
    const char     *fn;
    uint32_t        n_res;
    wasm_val_t      res;
    uint32_t        n_arg;
    wasm_val_t      arg[2];
    bool            ok;
} typed_job_t;

static void do_typed(void *arg)
{
    typed_job_t *j = arg;
    wasm_function_inst_t f = wasm_runtime_lookup_function(j->app->inst, j->fn);
    if (!f) {
        ESP_LOGE(TAG, "the module exports no '%s'", j->fn);
        return;
    }
    wasm_exec_env_t env = env_enter(j->app);
    if (!env) {
        return;
    }
    s_current_app = j->app;
    s_call_env = env;
    if (!wasm_runtime_call_wasm_a(env, f, j->n_res,
                                  j->n_res ? &j->res : NULL,
                                  j->n_arg, j->n_arg ? j->arg : NULL)) {
        fault(j->app, j->fn);
    } else {
        j->ok = true;
    }
    s_current_app = NULL;
    s_call_env = NULL;
}

bool cap_wasm_call_void(cap_wasm_app_t *app, const char *fn)
{
    if (!app || app->faulted) {
        return false;
    }
    typed_job_t j = { .app = app, .fn = fn, .n_res = 0, .n_arg = 0, .ok = false };
    on_worker(do_typed, &j);
    return j.ok;
}

int32_t cap_wasm_call_int(cap_wasm_app_t *app, const char *fn, bool *ok)
{
    if (ok) {
        *ok = false;
    }
    if (!app || app->faulted) {
        return 0;
    }
    typed_job_t j = { .app = app, .fn = fn, .n_res = 1, .n_arg = 0, .ok = false };
    on_worker(do_typed, &j);
    if (!j.ok || j.res.kind != WASM_I32) {
        return 0;
    }
    if (ok) {
        *ok = true;
    }
    return j.res.of.i32;
}

/* view(), and the whole of the ownership question.
 *
 * The module hands back one i64 rather than writing an out-parameter, because
 * an out-parameter would need somewhere in the module's memory to write to and
 * that is a second call or a sixth export. Packed, the offset is the high half
 * and the length the low half — which also means a module that returns 0 (the
 * natural "I have no view") is an offset of 0 and a length of 0, and is
 * refused below rather than read. */
/* The bytes `i64 fn(void)` points at, where they lie, or NULL. Translated
 * last: the pointer is good only until the next thing that allocates inside
 * the module, so the caller uses it at once. */
static const char *module_bytes(cap_wasm_app_t *app, const char *fn, uint32_t *len)
{
    if (!app || app->faulted) {
        return NULL;
    }
    typed_job_t j = { .app = app, .fn = fn, .n_res = 1, .n_arg = 0, .ok = false };
    on_worker(do_typed, &j);
    if (!j.ok || j.res.kind != WASM_I64) {
        return NULL;
    }
    uint64_t packed = (uint64_t) j.res.of.i64;
    uint32_t off = (uint32_t) (packed >> 32);
    *len = (uint32_t) (packed & 0xffffffffu);
    if (*len == 0) {
        ESP_LOGE(TAG, "%s offered no bytes", fn);
        return NULL;
    }
    /* The module said where and how long. Neither is trusted: this is the
     * check that makes a hostile or simply broken module unable to read the
     * host's memory through a plausible-looking offset. */
    if (!wasm_runtime_validate_app_addr(app->inst, off, *len)) {
        ESP_LOGE(TAG, "%s pointed outside its own memory (%u+%u)", fn,
                 (unsigned) off, (unsigned) *len);
        app->faulted = true;
        return NULL;
    }
    return wasm_runtime_addr_app_to_native(app->inst, off);
}

bool cap_wasm_call_bytes(cap_wasm_app_t *app, const char *fn, cap_wasm_sink_t sink, void *ctx)
{
    uint32_t len = 0;
    const char *src = module_bytes(app, fn, &len);
    return src && sink(ctx, src, len);
}

const char *cap_wasm_call_text(cap_wasm_app_t *app, const char *fn)
{
    uint32_t len = 0;
    const char *src = module_bytes(app, fn, &len);
    if (!src) {
        return NULL;
    }
    if (len > CAP_WASM_TEXT_MAX) {
        ESP_LOGE(TAG, "%s offered %u bytes; the bound is %d", fn,
                 (unsigned) len, CAP_WASM_TEXT_MAX);
        return NULL;
    }
    if (app->text_cap < len + 1) {
        char *grown = realloc(app->text, len + 1);
        if (!grown) {
            return NULL;
        }
        app->text = grown;
        app->text_cap = len + 1;
    }
    memcpy(app->text, src, len);
    app->text[len] = '\0';
    return app->text;
}

bool cap_wasm_call_with_text(cap_wasm_app_t *app, const char *fn,
                             const char *text)
{
    if (!app || app->faulted || !text) {
        return false;
    }
    if (strlen(text) > CAP_WASM_TEXT_MAX) {
        return false;
    }
    /* Nothing is written into the module here. The text is parked, the module
     * is called, and the module pulls it into a buffer of its own by calling
     * cap_wasm_text() - so the host never holds an address inside the module
     * and never makes it grow. */
    s_pending = text;
    typed_job_t j = { .app = app, .fn = fn, .n_res = 0, .n_arg = 0, .ok = false };
    on_worker(do_typed, &j);
    s_pending = NULL;
    return j.ok;
}

/* ---- close ------------------------------------------------------------ */

static void do_close(void *arg)
{
    cap_wasm_app_t *app = arg;
    s_modules--;   /* counted on the worker, which ends after this job when it reaches 0 */
    /* The ordinary path to the same release fault() uses: a resource a
     * well-behaved module already released itself is already untracked and
     * this finds nothing; one it forgot, or never got the chance to (the
     * screen moved on while a connection was still open), is still released
     * here rather than leaked. */
    release_resources(app);
#if CAP_WASM_ENV_SHARED
    /* The shared environment outlives every app; only its pointer to this
     * one must not. It is re-pointed before it is next used. */
    if (s_env && wasm_runtime_get_module_inst(s_env) == app->inst) {
        wasm_runtime_set_module_inst(s_env, NULL);
    }
    if (app->inst && --s_open == 0) {
        env_drop();
    }
#else
    if (app->env) {
        wasm_runtime_destroy_exec_env(app->env);
    }
#endif
    if (app->inst) {
        wasm_runtime_deinstantiate(app->inst);
    }
    if (app->module) {
        wasm_runtime_unload(app->module);
    }
    free(app->text);
    free(app->image);
    free(app);
}

void cap_wasm_close(cap_wasm_app_t *app)
{
    if (app) {
        on_worker(do_close, app);
    }
}

/* @req PLG-50 - takes and releases s_lock with no job queued, so this
 * returns only once whatever on_worker() call was already running (an
 * open() reading a caller's buffer, most plausibly) has finished. s_lock is
 * NULL until the first cap_wasm_up(), which nothing can have raced ahead of
 * without a module already open to be reading anything. */
void cap_wasm_quiesce(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    xSemaphoreGive(s_lock);
}
