/*
 * The `wasm` capability, over WAMR's classic interpreter.
 *
 * Interpreter and not AOT, deliberately. AOT is several times faster and needs
 * memory the MMU will execute, which is the problem this whole approach was
 * chosen to avoid — the moment downloaded bytes have to land somewhere
 * executable, the relocation and W^X questions come straight back. An
 * interpreter never asks for that, so a module is data all the way down.
 *
 * Two things about WAMR's ESP-IDF port cost real time to find, and both are
 * absorbed here so that no plugin has to know about them:
 *
 * 1. The loader writes into the module image while parsing it, so a module
 *    cannot be executed out of flash. cap_wasm_open() copies it into RAM,
 *    which means a module is resident at its full size for as long as it is
 *    open, on top of the instance and its linear memory.
 *
 * 2. os_self_thread() is pthread_self(), and IDF's pthread_self() asserts on
 *    a task it did not create. Calling into the runtime from app_main aborts
 *    with "Failed to find current thread ID!". So the runtime gets one worker
 *    thread created with pthread_create, and every entry point here marshals
 *    onto it. That also makes the runtime single-threaded by construction,
 *    which is the right default for something running untrusted modules.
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
#include "cap_wasm.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wasm_export.h"

static const char *TAG = "cap.wasm";

struct cap_wasm_app {
    wasm_module_t      module;
    wasm_module_inst_t inst;
    wasm_exec_env_t    env;
    uint8_t           *image;   /* our writable copy of the module */
    char              *text;    /* the last document copied out, ours to free */
    uint32_t           text_cap;
    bool               faulted;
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

static void *worker(void *unused)
{
    (void) unused;
    for (;;) {
        xSemaphoreTake(s_job, portMAX_DELAY);
        s_fn(s_arg);
        xSemaphoreGive(s_done);
    }
    return NULL;
}

static void on_worker(void (*fn)(void *), void *arg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_fn = fn;
    s_arg = arg;
    xSemaphoreGive(s_job);
    xSemaphoreTake(s_done, portMAX_DELAY);
    xSemaphoreGive(s_lock);
}

/* ---- imports ---------------------------------------------------------- */

/* The host functions a module may call, in WAMR's shape. The table has to
 * outlive every instance, so it is static rather than built per open.
 *
 * There are two trampolines and not one per import, because the caller's
 * function travels in NativeSymbol's `attachment` and comes back out of
 * wasm_runtime_get_function_attachment(). That is what lets this file publish
 * an import surface it knows nothing about: cap_wasm has never heard of
 * plug_refresh, and does not need to. */
#define MAX_HOST 16
static NativeSymbol s_natives[MAX_HOST + 1];   /* +1 for cap_wasm_text */
static size_t       s_natives_n;

/* The verb being delivered, for the length of one call into a module.
 *
 * A file static rather than a field on the app because the runtime is
 * single-threaded by construction - one worker, every entry point marshalled
 * onto it - so there is exactly one call in flight. If that ever stops being
 * true this is the first thing that breaks, which is why it is said here.
 */
static const char *s_pending;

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

esp_err_t cap_wasm_host(const cap_wasm_host_t *tab, size_t n)
{
    if (!tab || n > MAX_HOST) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cap_wasm_up() != ESP_OK) {
        return ESP_FAIL;
    }
    for (size_t i = 0; i < n; i++) {
        if (!tab[i].name || !tab[i].fn) {
            return ESP_ERR_INVALID_ARG;
        }
        s_natives[i].symbol     = tab[i].name;
        s_natives[i].attachment = tab[i].fn;
        switch (tab[i].kind) {
        case CAP_WASM_HOST_V:
            s_natives[i].func_ptr = (void *) h_v;
            s_natives[i].signature = "()";
            break;
        case CAP_WASM_HOST_S:
            s_natives[i].func_ptr = (void *) h_s;
            s_natives[i].signature = "($)";
            break;
        default:
            return ESP_ERR_INVALID_ARG;
        }
    }
    s_natives[n].symbol     = "cap_wasm_text";
    s_natives[n].func_ptr   = (void *) h_text;
    s_natives[n].signature  = "(*~)i";
    s_natives[n].attachment = NULL;
    n++;
    s_natives_n = n;
    /* "env" is the module name clang gives an undeclared import, so a module
     * writes `extern void plug_refresh(const char *);` and nothing else. */
    if (!wasm_runtime_register_natives("env", s_natives, (uint32_t) n)) {
        ESP_LOGE(TAG, "the runtime refused the import table");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "%u host imports published (%u asked for, plus cap_wasm_text)",
             (unsigned) n, (unsigned) (n - 1));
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
     * this phase exists to learn. Recorded as PLG-13 rather than built. */
    RuntimeInitArgs args;
    memset(&args, 0, sizeof(args));
    args.mem_alloc_type = Alloc_With_Allocator;
    args.mem_alloc_option.allocator.malloc_func = (void *) malloc;
    args.mem_alloc_option.allocator.realloc_func = (void *) realloc;
    args.mem_alloc_option.allocator.free_func = (void *) free;

    if (!wasm_runtime_full_init(&args)) {
        ESP_LOGE(TAG, "the runtime would not initialise");
        return ESP_FAIL;
    }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, WORKER_STACK);
    pthread_t tid;
    int err = pthread_create(&tid, &attr, worker, NULL);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        ESP_LOGE(TAG, "no worker thread (%d)", err);
        wasm_runtime_destroy();
        return ESP_ERR_NO_MEM;
    }
    pthread_detach(tid);

    s_up = true;
    ESP_LOGI(TAG, "runtime up (interpreter, system allocator, one worker)");
    return ESP_OK;
}

/* ---- open ------------------------------------------------------------- */

typedef struct {
    const uint8_t *module;
    size_t         len;
    uint32_t       stack;
    uint32_t       heap;
    cap_wasm_app_t *out;
} open_job_t;

static void do_open(void *arg)
{
    open_job_t *j = arg;
    char err[128] = {0};

    cap_wasm_app_t *app = calloc(1, sizeof(*app));
    if (!app) {
        return;
    }
    app->image = malloc(j->len);
    if (!app->image) {
        free(app);
        return;
    }
    memcpy(app->image, j->module, j->len);

    app->module = wasm_runtime_load(app->image, (uint32_t) j->len, err, sizeof(err));
    if (!app->module) {
        ESP_LOGE(TAG, "load: %s", err);
        free(app->image);
        free(app);
        return;
    }
    app->inst = wasm_runtime_instantiate(app->module, j->stack, j->heap,
                                         err, sizeof(err));
    if (!app->inst) {
        ESP_LOGE(TAG, "instantiate: %s", err);
        wasm_runtime_unload(app->module);
        free(app->image);
        free(app);
        return;
    }
    app->env = wasm_runtime_create_exec_env(app->inst, j->stack);
    if (!app->env) {
        ESP_LOGE(TAG, "no execution environment");
        wasm_runtime_deinstantiate(app->inst);
        wasm_runtime_unload(app->module);
        free(app->image);
        free(app);
        return;
    }
    j->out = app;
}

cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes)
{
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
    if (!wasm_runtime_call_wasm(j->app->env, f, 2, j->argv)) {
        fault(j->app, j->fn);
        return;
    }
    j->ok = true;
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
    if (!wasm_runtime_call_wasm_a(j->app->env, f, j->n_res,
                                  j->n_res ? &j->res : NULL,
                                  j->n_arg, j->n_arg ? j->arg : NULL)) {
        fault(j->app, j->fn);
        return;
    }
    j->ok = true;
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
const char *cap_wasm_call_text(cap_wasm_app_t *app, const char *fn)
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
    uint32_t len = (uint32_t) (packed & 0xffffffffu);
    if (len == 0 || len > CAP_WASM_TEXT_MAX) {
        ESP_LOGE(TAG, "%s offered %u bytes; the bound is %d", fn,
                 (unsigned) len, CAP_WASM_TEXT_MAX);
        return NULL;
    }
    /* The module said where and how long. Neither is trusted: this is the
     * check that makes a hostile or simply broken module unable to read the
     * host's memory through a plausible-looking offset. */
    if (!wasm_runtime_validate_app_addr(app->inst, off, len)) {
        ESP_LOGE(TAG, "%s pointed outside its own memory (%u+%u)", fn,
                 (unsigned) off, (unsigned) len);
        app->faulted = true;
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
    /* Translated last and used immediately: nothing between here and the
     * memcpy may allocate inside the module, or this pointer moves. */
    void *src = wasm_runtime_addr_app_to_native(app->inst, off);
    if (!src) {
        return NULL;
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
    if (app->env) {
        wasm_runtime_destroy_exec_env(app->env);
    }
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
