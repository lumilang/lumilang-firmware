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
 * Nothing here has run on hardware. It is measured and exercised under QEMU on
 * an ESP32-C3.
 */
/* @req PLG-12 */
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

/* ---- call ------------------------------------------------------------- */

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
        ESP_LOGE(TAG, "%s trapped: %s", j->fn,
                 wasm_runtime_get_exception(j->app->inst));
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
    if (!app) {
        return 0;
    }
    call_job_t j = { app, fn, { (uint32_t) a, (uint32_t) b }, false };
    on_worker(do_call, &j);
    if (ok) {
        *ok = j.ok;
    }
    return j.ok ? (int32_t) j.argv[0] : 0;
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
    free(app->image);
    free(app);
}

void cap_wasm_close(cap_wasm_app_t *app)
{
    if (app) {
        on_worker(do_close, app);
    }
}
