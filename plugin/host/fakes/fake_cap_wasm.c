/* @req PLG-21
 * A fake of the `wasm` capability. Exactly cap_wasm's exposes list.
 *
 * It does not interpret WebAssembly, and that bound is worth stating precisely
 * because it decides what a host test of a module-backed plugin is worth. What
 * can be checked here is the shim: that it opened a module, that it called the
 * agreed export, with the arguments it should have, in the order it should
 * have, and that it does something sensible when a call fails. What cannot be
 * checked here is the module. Whether the module computes the right answer is
 * a question for the real interpreter, and the answer is on the emulator -
 * plugin/plugins/calc-conformance runs the calculator's own test against both
 * the native plugin and the module on the device for exactly this reason.
 *
 * @mirrors plugin/caps/cap_wasm/cap_wasm.c
 *   cap_wasm_up            idempotent, and answers ESP_ERR_NO_MEM or ESP_FAIL
 *                          when the runtime will not come up
 *   cap_wasm_host          refuses a NULL table or a NULL name or fn in it
 *                          with ESP_ERR_INVALID_ARG; ESP_FAIL when the
 *                          runtime is not up. Over CAP_WASM_MAX_HOSTS
 *                          entries is not refused either, matching the real
 *                          capability's own design-discipline warning. The
 *                          count it reports is n + 1, because the real one
 *                          publishes cap_wasm_text alongside whatever it
 *                          was handed
 *   cap_wasm_open          brings the runtime up itself, and answers NULL for
 *                          anything that does not load - here, anything that
 *                          is not four magic bytes and at least eight long
 *   every call             refuses a NULL app, a closed one, a faulted one and
 *                          a missing export; the i32 and int forms write
 *                          *ok = false before anything else, so a caller that
 *                          ignores the return value still sees the failure
 *   a trap                 faults the app for good: every later call into it
 *                          refuses without reaching the module, and
 *                          cap_wasm_faulted() says so
 *   cap_wasm_faulted(NULL) true - no app is not a working app
 *   cap_wasm_close         ignores NULL
 *
 * What is not modelled is the interpreter, and therefore the two refusals that
 * only it can produce: a module that loads but will not instantiate, and a
 * call that runs out of the stack it was opened with.
 *
 * cap_wasm_call_i32 used to ignore `a` and `b` entirely and answer on the
 * function name alone, which made it unable to tell add(2,3) from add(99,-1) -
 * a double that cannot distinguish those cannot stand in for anything that
 * computes. It records them now, and fake_wasm_compute() lets a test give an
 * export real behaviour instead of a constant.
 *
 * cap_wasm_async.c is compiled in alongside this file (see fake_for() in
 * plugin/host/harness.py) for a reason that is not this annotation's shape:
 * it does not stand in for anything `wasm`'s own capability.json publishes,
 * it is PLG-38's task bridge that a plugin using cap_ws_wasm.h (samsung-tv-
 * wasm, first) calls directly. wasm_real_parts() already compiles the same
 * file unchanged for --wasm=real; this is the fake path's copy of that,
 * plain code rather than `@double-uses-real` because there is no capability
 * surface here to check the real file against.
 */
#include "cap_wasm.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

/* PLG-38: the same two-slot registry the real capability and its double
 * carry, so a plugin's shim links and behaves the same way against every
 * tier - see cap_wasm.h's own comment on cap_wasm_track() for the bound. */
struct cap_wasm_app {
    int open;
    int faulted;
    struct {
        void                *resource;
        cap_wasm_release_fn  release;
    } res[CAP_WASM_MAX_RESOURCES];
};

/* Not cleared to NULL between calls, unlike the real capability and its
 * WAMR-backed double: this fake never actually runs a module, so there is no
 * background task racing to read it after the call that mattered has ended,
 * and a test using this tier for resource tracking cares which app called
 * last, not the tighter "only during a call" guarantee those tiers give. */
static cap_wasm_app_t *s_current_app;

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

#define MAX_FN   8
#define MAX_TEXT 512

static struct {
    char     fn[32];
    int32_t  result;
    char     text[MAX_TEXT];
    int      has_text;
    int      trap;
    int32_t (*compute)(int32_t, int32_t);
} s_fn[MAX_FN];
static int s_nfn;

static esp_err_t s_up = ESP_OK;
static int s_calls;

/* Two, because the real capability allocates an app per open and a plugin
 * that holds one while opening another is a thing it can do. What a test
 * reads back is how many are open, which is how a module leak shows up. */
static struct cap_wasm_app s_app[2];
static int s_open;

/* The last thing a plugin sent inwards, and the last pair of integers it sent,
 * so a test can assert on what was asked rather than only on what came back. */
static char    s_last_text[MAX_TEXT];
static int32_t s_last_a, s_last_b;
static size_t  s_imports;

void fake_wasm_reset(void)
{
    s_nfn = 0;
    s_up = ESP_OK;
    s_calls = 0;
    memset(s_app, 0, sizeof(s_app));
    s_open = 0;
    s_last_text[0] = '\0';
    s_last_a = s_last_b = 0;
    s_imports = 0;
    memset(s_fn, 0, sizeof(s_fn));
}

static int find(const char *fn)
{
    for (int i = 0; i < s_nfn; i++) {
        if (!strcmp(s_fn[i].fn, fn)) return i;
    }
    return -1;
}

/* --- the capability's own surface ------------------------------------- */

esp_err_t cap_wasm_up(void) { return s_up; }

esp_err_t cap_wasm_host(const cap_wasm_host_t *tab, size_t n)
{
    if (!tab) return ESP_ERR_INVALID_ARG;
    for (size_t i = 0; i < n; i++) {
        if (!tab[i].name || !tab[i].fn) return ESP_ERR_INVALID_ARG;
    }
    /* Over CAP_WASM_MAX_HOSTS is a warning on the real capability, not a
     * refusal - matched here so a shim test does not see a table refused on
     * this tier that the device would accept. Nothing here has a fixed
     * array to size, so there is nothing else to change. */
    if (s_up != ESP_OK) return ESP_FAIL;
    /* The real one adds cap_wasm_text to whatever it was handed, so a test
     * counting the import surface sees the same number here. */
    s_imports = n + 1;
    return ESP_OK;
}

cap_wasm_app_t *cap_wasm_open(const uint8_t *module, size_t len,
                              uint32_t stack_bytes, uint32_t heap_bytes)
{
    (void) stack_bytes;
    (void) heap_bytes;
    if (s_up != ESP_OK || !module || len < 8) return NULL;
    /* The four magic bytes, because a plugin handing this capability
     * something that is not a module is a bug the fake can still find. */
    if (memcmp(module, "\0asm", 4) != 0) return NULL;
    for (size_t i = 0; i < sizeof(s_app) / sizeof(s_app[0]); i++) {
        if (!s_app[i].open) {
            s_app[i].open = 1;
            s_app[i].faulted = 0;
            s_open++;
            return &s_app[i];
        }
    }
    return NULL;
}

/* Every call goes through here, so the refusal order is stated once. */
static int enter(cap_wasm_app_t *app, const char *fn)
{
    if (!app || !app->open || app->faulted || !fn) return -1;
    s_current_app = app;   /* PLG-38: for the length of this call, as on every tier */
    s_calls++;
    int i = find(fn);
    if (i < 0) return -1;               /* a missing export */
    if (s_fn[i].trap) {
        app->faulted = 1;               /* and it stays faulted */
        release_resources(app);         /* PLG-38: same as the real fault() */
        return -1;
    }
    return i;
}

int32_t cap_wasm_call_i32(cap_wasm_app_t *app, const char *fn,
                          int32_t a, int32_t b, bool *ok)
{
    if (ok) *ok = false;
    s_last_a = a;
    s_last_b = b;
    int i = enter(app, fn);
    if (i < 0) return 0;
    if (ok) *ok = true;
    return s_fn[i].compute ? s_fn[i].compute(a, b) : s_fn[i].result;
}

bool cap_wasm_call_void(cap_wasm_app_t *app, const char *fn)
{
    return enter(app, fn) >= 0;
}

int32_t cap_wasm_call_int(cap_wasm_app_t *app, const char *fn, bool *ok)
{
    if (ok) *ok = false;
    int i = enter(app, fn);
    if (i < 0) return 0;
    if (ok) *ok = true;
    return s_fn[i].result;
}

const char *cap_wasm_call_text(cap_wasm_app_t *app, const char *fn)
{
    int i = enter(app, fn);
    if (i < 0 || !s_fn[i].has_text) return NULL;
    return s_fn[i].text;
}

bool cap_wasm_call_bytes(cap_wasm_app_t *app, const char *fn, cap_wasm_sink_t sink, void *ctx)
{
    const char *t = cap_wasm_call_text(app, fn);
    return t && sink(ctx, t, strlen(t));
}

bool cap_wasm_call_with_text(cap_wasm_app_t *app, const char *fn,
                             const char *text)
{
    if (!text) return false;
    snprintf(s_last_text, sizeof(s_last_text), "%s", text);
    return enter(app, fn) >= 0;
}

bool cap_wasm_faulted(const cap_wasm_app_t *app)
{
    return app ? (app->faulted != 0) : true;
}

void cap_wasm_close(cap_wasm_app_t *app)
{
    if (app && app->open) {
        release_resources(app);
        app->open = 0;
        s_open--;
    }
}

/* No worker thread here - every call above runs synchronously on the
 * caller's own stack, so there is never anything in flight to wait out. */
void cap_wasm_quiesce(void) {}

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

/* No module here to unwind, so a verb that asks to suspend is told it cannot -
 * the same path a real module built without --asyncify takes, which makes this
 * double the one to test a shim's refusal branch against. @req PLG-64 */
bool cap_wasm_suspend(uint32_t data_addr)
{
    (void) data_addr;
    return false;
}

bool cap_wasm_resumed(void)
{
    return false;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_wasm_set_up(esp_err_t err) { s_up = err; }

static int slot(const char *fn)
{
    int i = find(fn ? fn : "");
    if (i >= 0) return i;
    if (s_nfn >= MAX_FN) return -1;
    i = s_nfn++;
    memset(&s_fn[i], 0, sizeof(s_fn[i]));
    snprintf(s_fn[i].fn, sizeof(s_fn[0].fn), "%s", fn ? fn : "");
    return i;
}

void fake_wasm_answer(const char *fn, int32_t result)
{
    int i = slot(fn);
    if (i >= 0) s_fn[i].result = result;
}

void fake_wasm_text(const char *fn, const char *text)
{
    int i = slot(fn);
    if (i < 0) return;
    snprintf(s_fn[i].text, sizeof(s_fn[0].text), "%s", text ? text : "");
    s_fn[i].has_text = 1;
}

void fake_wasm_compute(const char *fn, int32_t (*f)(int32_t, int32_t))
{
    int i = slot(fn);
    if (i >= 0) s_fn[i].compute = f;
}

void fake_wasm_trap(const char *fn)
{
    int i = slot(fn);
    if (i >= 0) s_fn[i].trap = 1;
}

int         fake_wasm_call_count(void) { return s_calls; }
int         fake_wasm_open_apps(void)  { return s_open; }
const char *fake_wasm_last_text(void)  { return s_last_text[0] ? s_last_text : NULL; }
int32_t     fake_wasm_last_a(void)     { return s_last_a; }
int32_t     fake_wasm_last_b(void)     { return s_last_b; }
int         fake_wasm_imports(void)    { return (int) s_imports; }
