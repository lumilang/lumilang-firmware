/* @req PLG-21
 * @req PLG-29
 * @req PLG-38
 * The `wasm` capability on the host, over the same interpreter the device runs.
 *
 * plugin/host/fakes/fake_cap_wasm.c states the bound this file exists to
 * remove: the fake never interprets WebAssembly, so a host test of a
 * module-backed plugin could check the shim's call sequence and nothing about
 * the module. Both are wanted and they are different tools. The fake is the
 * right double for "did the shim call plug_init before plug_view, and what
 * does it do when the call fails" - it can be told to trap on demand, which
 * a real interpreter cannot. This one is the right one for "does the module
 * compute the right answer, and does it give its memory back", which the fake
 * cannot answer at all. harness.py --wasm picks, and prints which it picked,
 * because a run that does not say which of the two it used is a run nobody
 * can read.
 *
 * WAMR 2.4.0, classic interpreter, built for x86-64 Linux by the seed-wamr
 * initContainer in k8s/esp32-lab/tiny-template.yml and mounted read-only at
 * $WAMR_HOST (/opt/wamr). Classic and not fast-interp because that is what
 * cap_wasm.c builds on the device: the two interpreters differ in how a
 * module is prepared and therefore in what a malformed one does, and a host
 * run is only evidence if it is the same interpreter.
 *
 * @mirrors plugin/caps/cap_wasm/cap_wasm.c
 *   cap_wasm_up            idempotent, and answers ESP_FAIL when the runtime
 *                          will not initialise
 *   cap_wasm_host          refuses a NULL table or a NULL name or fn in it
 *                          with ESP_ERR_INVALID_ARG; ESP_FAIL when the
 *                          runtime is not up. Over CAP_WASM_MAX_HOSTS
 *                          entries logs a warning once and registers anyway
 *                          - a design-discipline signal, not a refusal.
 *                          Publishes cap_wasm_text alongside whatever
 *                          it was handed, under the module name "env", with
 *                          the same five WAMR signatures - "()", "($)",
 *                          "()i", "($)i" and "(*~)i" (PLG-38's three
 *                          value-returning shapes are the last three; the
 *                          first two are calculator-wasm's original pair)
 *   cap_wasm_open          brings the runtime up itself, copies the image
 *                          because the loader writes into it, and answers
 *                          NULL for anything that does not load, does not
 *                          instantiate or does not fit
 *   every call             refuses a NULL app, a faulted one and a missing
 *                          export; the i32 and int forms write *ok = false
 *                          before anything else
 *   a trap                 faults the app for good, clears the exception off
 *                          the instance so the teardown path still runs, and
 *                          leaves the caller to decide what to show
 *   cap_wasm_call_text     refuses 0 and anything over CAP_WASM_TEXT_MAX,
 *                          validates (offset, length) against the module's
 *                          own memory - faulting the app if it points
 *                          outside - and copies out. The copy belongs to the
 *                          app and lives until the next call or the close
 *   cap_wasm_call_with_text parks the text and lets the module pull it in
 *                          through the cap_wasm_text import; nothing is
 *                          written into the module and nothing makes it grow
 *   cap_wasm_faulted(NULL) true - no app is not a working app
 *   cap_wasm_close         ignores NULL, and gives the whole instance back
 *   cap_wasm_suspend       unwinds the module out of the host function that
 *                          is running, and answers false - having said which
 *                          export is missing - when the module carries no
 *                          asyncify_start_unwind (PLG-64)
 *   cap_wasm_resumed       the other half, called when the same host function
 *                          is re-entered during a rewind
 *
 * One thing is deliberately not mirrored, and it is the one difference worth
 * knowing about. The device runs every entry point on a single worker thread
 * created with pthread_create, because IDF's pthread_self() asserts on a task
 * it did not create and calling into WAMR from app_main aborts. Linux has no
 * such rule, so here the interpreter runs on the calling thread. The
 * observable consequence is that this file cannot reproduce a deadlock or a
 * re-entrancy bug in that marshalling, and the emulator remains the only
 * place those show up.
 */
#include "cap_wasm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wasm_export.h"

struct cap_wasm_app {
    wasm_module_t      module;
    wasm_module_inst_t inst;
    wasm_exec_env_t    env;
    uint8_t           *image;   /* our writable copy of the module */
    char              *text;    /* the last document copied out, ours to free */
    uint32_t           text_cap;
    bool               faulted;
    /* PLG-38: mirrors cap_wasm.c's own field - see cap_wasm.h's comment on
     * cap_wasm_track() for the two-slot bound. */
    struct {
        void                *resource;
        cap_wasm_release_fn  release;
    } res[CAP_WASM_MAX_RESOURCES];
};

static bool s_up;

/* ---- imports ---------------------------------------------------------- */

/* Mirrors cap_wasm.c's own s_natives: heap-allocated by cap_wasm_host(),
 * sized to exactly what that call asks for, rather than a fixed array a
 * literal here would have to be kept in step with by hand. */
static NativeSymbol *s_natives;
static bool          s_hosts_warned;   /* cap_wasm.c's own "say it once" */

/* The verb being delivered, for the length of one call into a module. A file
 * static for the same reason it is one on the device: there is one call in
 * flight, and here that is true because a host test is one thread rather than
 * because a worker enforces it. */
static const char *s_pending;

/* Mirrors cap_wasm.c's s_current_app: cap_wasm_current_app(). */
static cap_wasm_app_t *s_current_app;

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

static void h_s(wasm_exec_env_t env, const char *s)
{
    cap_wasm_host_s_fn f = (cap_wasm_host_s_fn) wasm_runtime_get_function_attachment(env);
    if (f) {
        f(s ? s : "");
    }
}

/* PLG-38's three value-returning shapes; see cap_wasm.c's own copy of these
 * for why they exist. Mirrored rather than shared because this whole file is
 * the host's copy of the device's WAMR glue, not a shared source. */
static int32_t h_i(wasm_exec_env_t env)
{
    cap_wasm_host_i_fn f = (cap_wasm_host_i_fn) wasm_runtime_get_function_attachment(env);
    return f ? f() : 0;
}

static int32_t h_si(wasm_exec_env_t env, const char *s)
{
    cap_wasm_host_si_fn f = (cap_wasm_host_si_fn) wasm_runtime_get_function_attachment(env);
    return f ? f(s ? s : "") : 0;
}

static int32_t h_buf(wasm_exec_env_t env, char *buf, uint32_t cap)
{
    cap_wasm_host_buf_fn f = (cap_wasm_host_buf_fn) wasm_runtime_get_function_attachment(env);
    if (!f || !buf || cap == 0) {
        return 0;
    }
    return f(buf, cap);
}

/* ---- up --------------------------------------------------------------- */

esp_err_t cap_wasm_up(void)
{
    if (s_up) {
        return ESP_OK;
    }
    /* The system allocator, exactly as on the device, because it is what makes
     * the module's cost measurable: plugin/test/wasm_conformance.c reads the
     * process's live heap either side of an open and a close, and a pool would
     * hide the number that check is about. */
    RuntimeInitArgs args;
    memset(&args, 0, sizeof(args));
    args.mem_alloc_type = Alloc_With_Allocator;
    args.mem_alloc_option.allocator.malloc_func = (void *) malloc;
    args.mem_alloc_option.allocator.realloc_func = (void *) realloc;
    args.mem_alloc_option.allocator.free_func = (void *) free;

    if (!wasm_runtime_full_init(&args)) {
        fprintf(stderr, "cap.wasm: the runtime would not initialise\n");
        return ESP_FAIL;
    }
    s_up = true;
    return ESP_OK;
}

/* One slot filled from `entry`'s own kind; false for a NULL name/fn or a
 * kind not among the five cap_wasm_host_t supports. Split out of
 * cap_wasm_host() - cap_wasm.c does the same and for the same reason - so
 * the switch's five cases are not charged against that function's own
 * complexity. */
static bool fill_native(NativeSymbol *slot, const cap_wasm_host_t *entry)
{
    if (!entry->name || !entry->fn) {
        return false;
    }
    slot->symbol     = entry->name;
    slot->attachment = entry->fn;
    /* The shape, with PLG-64's CAP_WASM_BLOCKS taken off - cap_wasm.c
     * does the same and for the same reason. @req PLG-64 */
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
    if (n > UINT32_MAX - 1) {
        return ESP_ERR_INVALID_ARG;
    }
    if (n > CAP_WASM_MAX_HOSTS && !s_hosts_warned) {
        s_hosts_warned = true;
        fprintf(stderr, "cap.wasm: an import table asks for %u host verb(s) "
                "(first '%s'), over the %u CAP_WASM_MAX_HOSTS design "
                "threshold. Not refused - see cap_wasm.h.\n", (unsigned) n,
                tab[0].name ? tab[0].name : "?", (unsigned) CAP_WASM_MAX_HOSTS);
    }
    if (cap_wasm_up() != ESP_OK) {
        return ESP_FAIL;
    }
    NativeSymbol *fresh = calloc(n + 1, sizeof(*fresh));
    if (!fresh) {
        return ESP_ERR_NO_MEM;
    }
    if (!fill_natives(fresh, tab, n)) {
        free(fresh);
        return ESP_ERR_INVALID_ARG;
    }
    size_t total = n + 1;
    if (!wasm_runtime_register_natives("env", fresh, (uint32_t) total)) {
        fprintf(stderr, "cap.wasm: the runtime refused the import table\n");
        free(fresh);
        return ESP_FAIL;
    }
    /* As cap_wasm.c: WAMR keeps each registered table, so the earlier one is unregistered before it is freed. */
    wasm_runtime_unregister_natives("env", s_natives);
    free(s_natives);
    s_natives = fresh;
    return ESP_OK;
}

/* ---- open ------------------------------------------------------------- */

cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes)
{
    char err[128] = {0};

    if (cap_wasm_up() != ESP_OK || !module || len == 0) {
        return NULL;
    }
    cap_wasm_app_t *app = calloc(1, sizeof(*app));
    if (!app) {
        return NULL;
    }
    /* The copy is not host-side caution, it is the loader's requirement: WAMR
     * writes into the image while parsing it, which on the device is why a
     * module cannot run out of flash. Copying here too keeps the two RAM
     * figures comparable - a module is resident at its full size for as long
     * as it is open in both places. */
    app->image = malloc(len);
    if (!app->image) {
        free(app);
        return NULL;
    }
    memcpy(app->image, module, len);

    app->module = wasm_runtime_load(app->image, (uint32_t) len, err, sizeof(err));
    if (!app->module) {
        fprintf(stderr, "cap.wasm: load: %s\n", err);
        free(app->image);
        free(app);
        return NULL;
    }
    app->inst = wasm_runtime_instantiate(app->module, stack_bytes, heap_bytes,
                                         err, sizeof(err));
    if (!app->inst) {
        fprintf(stderr, "cap.wasm: instantiate: %s\n", err);
        wasm_runtime_unload(app->module);
        free(app->image);
        free(app);
        return NULL;
    }
    app->env = wasm_runtime_create_exec_env(app->inst, stack_bytes);
    if (!app->env) {
        fprintf(stderr, "cap.wasm: no execution environment\n");
        wasm_runtime_deinstantiate(app->inst);
        wasm_runtime_unload(app->module);
        free(app->image);
        free(app);
        return NULL;
    }
    return app;
}

/* ---- calling ---------------------------------------------------------- */

bool cap_wasm_faulted(const cap_wasm_app_t *app)
{
    return app ? app->faulted : true;
}

/* ---- resources (PLG-38) - mirrors cap_wasm.c's own copy ----------------- */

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
 * cap_wasm.h carries the argument and cap_wasm.c carries why these two cannot
 * go through the public call surface. What is local to this mirror: each app
 * here owns its own execution environment, where the device shares one and
 * grows it, so the environment a host function is running on is simply
 * s_current_app->env and there is no second static to keep in step.
 * @req PLG-64
 */
static bool call_here(const char *fn, uint32_t argc, uint32_t *argv)
{
    if (!s_current_app || !s_current_app->env) {
        fprintf(stderr, "cap_wasm: %s outside a module call\n", fn);
        return false;
    }
    wasm_function_inst_t f = wasm_runtime_lookup_function(s_current_app->inst, fn);
    if (!f) {
        fprintf(stderr, "cap_wasm: the module exports no '%s': it was built "
                        "without --asyncify, so it cannot suspend\n", fn);
        return false;
    }
    if (!wasm_runtime_call_wasm(s_current_app->env, f, argc, argv)) {
        const char *ex = wasm_runtime_get_exception(s_current_app->inst);
        fprintf(stderr, "cap_wasm: %s trapped: %s\n", fn, ex ? ex : "(none)");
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

/* One place decides that an app is finished, so every entry point agrees about
 * it. The exception is cleared off the instance because leaving it set makes
 * WAMR refuse the teardown path too; the flag stays, so nothing calls into it
 * again in the meantime. */
static void fault(cap_wasm_app_t *app, const char *fn)
{
    const char *ex = wasm_runtime_get_exception(app->inst);
    fprintf(stderr, "cap.wasm: %s trapped: %s - the app is finished, "
            "the panel is not\n", fn, ex ? ex : "(no exception recorded)");
    app->faulted = true;
    wasm_runtime_clear_exception(app->inst);
    release_resources(app);
}

static wasm_function_inst_t entry(cap_wasm_app_t *app, const char *fn)
{
    if (!app || app->faulted || !fn) {
        return NULL;
    }
    wasm_function_inst_t f = wasm_runtime_lookup_function(app->inst, fn);
    if (!f) {
        fprintf(stderr, "cap.wasm: the module exports no '%s'\n", fn);
    }
    return f;
}

int32_t cap_wasm_call_i32(cap_wasm_app_t *app, const char *fn,
                          int32_t a, int32_t b, bool *ok)
{
    if (ok) {
        *ok = false;
    }
    wasm_function_inst_t f = entry(app, fn);
    if (!f) {
        return 0;
    }
    uint32_t argv[2] = { (uint32_t) a, (uint32_t) b };
    s_current_app = app;
    if (!wasm_runtime_call_wasm(app->env, f, 2, argv)) {
        fault(app, fn);
        s_current_app = NULL;
        return 0;
    }
    s_current_app = NULL;
    if (ok) {
        *ok = true;
    }
    return (int32_t) argv[0];
}

/* The typed calls share one helper for the same reason the device's do: what
 * differs between them is only how many results WAMR is asked for. */
static bool typed(cap_wasm_app_t *app, const char *fn, uint32_t n_res,
                  wasm_val_t *res)
{
    wasm_function_inst_t f = entry(app, fn);
    if (!f) {
        return false;
    }
    s_current_app = app;
    if (!wasm_runtime_call_wasm_a(app->env, f, n_res, n_res ? res : NULL, 0, NULL)) {
        fault(app, fn);
        s_current_app = NULL;
        return false;
    }
    s_current_app = NULL;
    return true;
}

bool cap_wasm_call_void(cap_wasm_app_t *app, const char *fn)
{
    return typed(app, fn, 0, NULL);
}

int32_t cap_wasm_call_int(cap_wasm_app_t *app, const char *fn, bool *ok)
{
    if (ok) {
        *ok = false;
    }
    wasm_val_t res;
    if (!typed(app, fn, 1, &res) || res.kind != WASM_I32) {
        return 0;
    }
    if (ok) {
        *ok = true;
    }
    return res.of.i32;
}

/* The bytes `i64 fn(void)` points at, where they lie, or NULL. */
static const char *module_bytes(cap_wasm_app_t *app, const char *fn, uint32_t *len)
{
    wasm_val_t res;
    if (!typed(app, fn, 1, &res) || res.kind != WASM_I64) {
        return NULL;
    }
    uint64_t packed = (uint64_t) res.of.i64;
    uint32_t off = (uint32_t) (packed >> 32);
    *len = (uint32_t) (packed & 0xffffffffu);
    if (*len == 0) {
        fprintf(stderr, "cap.wasm: %s offered no bytes\n", fn);
        return NULL;
    }
    /* The module said where and how long. Neither is trusted: this is the
     * check that makes a hostile or simply broken module unable to read the
     * host's memory through a plausible-looking offset. */
    if (!wasm_runtime_validate_app_addr(app->inst, off, *len)) {
        fprintf(stderr, "cap.wasm: %s pointed outside its own memory (%u+%u)\n",
                fn, (unsigned) off, (unsigned) *len);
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
        fprintf(stderr, "cap.wasm: %s offered %u bytes; the bound is %d\n",
                fn, (unsigned) len, CAP_WASM_TEXT_MAX);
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
    s_pending = text;
    bool ok = typed(app, fn, 0, NULL);
    s_pending = NULL;
    return ok;
}

/* ---- close ------------------------------------------------------------ */

void cap_wasm_close(cap_wasm_app_t *app)
{
    if (!app) {
        return;
    }
    release_resources(app);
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

/* This double calls WAMR straight from the caller's own stack - no worker
 * thread the device's pthread_self() constraint (line 59) forces - so
 * there is never a call in flight on another thread to wait out. */
void cap_wasm_quiesce(void) {}
