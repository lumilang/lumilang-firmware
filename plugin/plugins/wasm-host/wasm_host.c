/*
 * The module host. Five entry points in, five exports out, and the bytes come
 * from a provider rather than from a symbol.
 *
 * This is calculator-wasm's shim with the one plugin-specific thing taken out
 * of it. Everything that file does - open lazily, close on stop(), re-open on
 * the next view(), render a document that says so when the module will not
 * answer - is the same for any module, so it is here once and the module is an
 * argument. What the image carries today is the calculator, from the same
 * source and the same link line calculator-wasm uses, which is why this plugin
 * is worth having before anything can push bytes at it: the host is exercised
 * on every boot against a module whose behaviour twenty checks already pin
 * (plugin/plugins/calc-conformance).
 *
 * The sandbox is not softened by the bytes being an argument, and the four
 * things that keep that true are not local to this file. cap_wasm refuses
 * anything that is not a WebAssembly module before it allocates, gives every
 * module a linear memory the allocator can account for, fails the open of a
 * module whose stack bounds cannot be established, and latches a trap so a
 * faulted module is never called again. What this file owns is the fifth: the
 * import table below is the whole of a module's reach and does not grow
 * because the module arrived from somewhere new. See wasm_host.h.
 */
/* @req PLG-12 */
/* @req PLG-16 */
#include "wasm_host.h"

#include <stdio.h>
#include <string.h>

#include "cap_wasm.h"
#include "esp_log.h"
#include "esp_system.h"
#include "plug.h"

static const char *TAG = "wasm.host";

/* The module composed into this image, and the only thing here that knows a
 * blob exists. EMBED_FILES names it; see CMakeLists.txt. */
extern const uint8_t mod_wasm_start[] asm("_binary_module_wasm_start");
extern const uint8_t mod_wasm_end[]   asm("_binary_module_wasm_end");

/* The interpreter's own stack: the operand stack and call frames WAMR keeps in
 * native RAM while a call is running, nothing to do with the module's stack
 * inside its linear memory. 1024 is calculator-wasm's swept figure - 512
 * passes its twenty checks, 384 overflows in plug_event - and it is what every
 * resident module costs while one of them is open, because cap_wasm shares one
 * execution environment sized to the largest stack asked for. A module that
 * needs more than this fails at open with cap_wasm naming the stack size,
 * which is the loud failure; it is not a knob here because a knob would be one
 * more thing a caller could get wrong without finding out until it recursed.
 *
 * No app heap at all: a verb arrives in a buffer the module names rather than
 * one the host allocates inside it, which is what lets a module run in a
 * single page of linear memory. */
#define MODULE_STACK 1024
#define MODULE_HEAP  0

static cap_wasm_app_t *s_app;
static bool            s_broken;      /* it faulted, or it would not open */

/* The byte provider. `s_bytes` NULL means the module this image carries, so
 * the ordinary boot goes through the same seam a pushed module will and there
 * is no second path to keep working. `s_swap` is the request; it is honoured
 * in ensure(), on the task that renders, for the reason wasm_host.h gives. */
static const uint8_t *s_bytes;
static size_t         s_len;
static bool           s_swap;

/* The outward half of plug.h, as the two functions a module imports - and the
 * one place where hosting a plugin is genuinely different from linking it.
 *
 * These do not run on the thread that called into the module. cap_wasm owns a
 * worker thread and marshals every call onto it, because IDF's pthread_self()
 * asserts on a task it did not create and WAMR calls it on every entry; that
 * is written up in cap_wasm.c. The consequence is that an import executes on
 * the worker while the UI task sits in the semaphore waiting for it - so an
 * import that calls plug_refresh() drives LumiLang, and therefore LVGL, from the
 * wrong thread. LVGL is single-threaded, and what that looks like on a panel
 * is not a warning: the draw loop stops. The control channel still answers
 * ALIVE, the emulator still reports the firmware as booted, and the widget tree
 * comes back empty forever. It is invisible to the conformance run, because
 * hp_boot()'s renderer records a string and never touches LVGL.
 *
 * So an import records what was asked for and nothing else. flush() below
 * happens on the caller's own thread once the module has returned. The rule
 * for anything added here is: a host import may compute, and may not call the
 * core. */
static char s_note[512];
static bool s_want_refresh;
static bool s_want_home;

static void h_refresh(const char *state_json)
{
    snprintf(s_note, sizeof(s_note), "%s", state_json ? state_json : "");
    s_want_refresh = true;
}

static void h_home(void) { s_want_home = true; }

/* Back on the calling task. Order matters and matches the native plugin: a
 * verb that redraws redraws, and a verb that goes home goes home. */
static void flush(void)
{
    if (s_want_refresh) {
        s_want_refresh = false;
        plug_refresh(s_note);
    }
    if (s_want_home) {
        s_want_home = false;
        /* This can close us, through stop(). Nothing below may touch s_app. */
        plug_home();
    }
}

/* The whole of a module's reach. Two entries, and adding a third is an ABI
 * change and a reach change at once - see wasm_host.h. */
static const cap_wasm_host_t HOSTS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) h_refresh },
    { "plug_home",    CAP_WASM_HOST_V, (void *) h_home    },
};

/* Shown instead of the module's own screen when it is not answering. It is a
 * real LumiLang document because a panel that fails to parse its fallback has
 * failed twice (DEV-9, PLG-16). */
static const char BROKEN_VIEW[] =
    "{\"lumilang\":1,\"id\":\"wasm_stopped\",\"root\":{\"type\":\"col\",\"width\":\"fill\","
    "\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"label\",\"id\":\"wasm_stopped_title\",\"text\":\"module stopped\","
    "\"class\":\"big\"}]},"
    "\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"muted\"}}}";

static const uint8_t *module_bytes(size_t *len)
{
    if (s_bytes) {
        *len = s_len;
        return s_bytes;
    }
    *len = (size_t) (mod_wasm_end - mod_wasm_start);
    return mod_wasm_start;
}

static void drop(void)
{
    if (s_app) {
        size_t before = esp_get_free_heap_size();
        cap_wasm_close(s_app);
        s_app = NULL;
        size_t after = esp_get_free_heap_size();
        /* Whether a whole linear memory comes back, which is the stronger
         * claim PLG-12's note says PLG-15 turns into for a module. */
        printf("@@MODHOST {\"closed\":true,\"freed\":%d,\"free\":%u}\n",
               (int) after - (int) before, (unsigned) after);
    }
}

static bool ensure(void)
{
    if (s_swap) {
        /* The swap happens here and nowhere else, on the task that renders. */
        s_swap = false;
        drop();
        s_broken = false;
    }
    if (s_broken) {
        return false;
    }
    if (s_app) {
        if (!cap_wasm_faulted(s_app)) {
            return true;
        }
        /* It trapped. Let go of the instance so the memory comes back, and
         * remember, so this is reported once rather than every frame. */
        ESP_LOGE(TAG, "the module faulted — showing that instead of its screen");
        cap_wasm_close(s_app);
        s_app = NULL;
        s_broken = true;
        return false;
    }
    size_t len = 0;
    const uint8_t *bytes = module_bytes(&len);
    size_t before = esp_get_free_heap_size();
    s_app = cap_wasm_open(bytes, len, MODULE_STACK, MODULE_HEAP);
    size_t after = esp_get_free_heap_size();
    /* Which bytes ran, and what they cost, at the two moments those mean
     * something. `pushed` is the fact a board reporting what it is running
     * needs; cap_wasm's own @@WASMOPEN carries the split. */
    printf("@@MODHOST {\"module\":%u,\"pushed\":%s,\"open\":%s,"
           "\"before\":%u,\"after\":%u,\"cost\":%d}\n",
           (unsigned) len, s_bytes ? "true" : "false", s_app ? "true" : "false",
           (unsigned) before, (unsigned) after, (int) before - (int) after);
    if (!s_app) {
        ESP_LOGE(TAG, "the module would not open (%u bytes)", (unsigned) len);
        s_broken = true;
        return false;
    }
    bool ok = false;
    int32_t rc = cap_wasm_call_int(s_app, "plug_init", &ok);
    if (!ok || rc != 0) {
        ESP_LOGE(TAG, "plug_init said %ld (ok=%d)", (long) rc, (int) ok);
        cap_wasm_close(s_app);
        s_app = NULL;
        s_broken = true;
        return false;
    }
    return true;
}

esp_err_t wasm_host_module(const uint8_t *bytes, size_t len)
{
    if (bytes && len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Refused here, not at the next view, so a caller offering bytes to every
     * host learns now that these are not a module. @req PLG-49 */
    if (bytes && (len < 4 || memcmp(bytes, "\0asm", 4) != 0)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* Whatever s_bytes held before this line may be mid-open() on the
     * render task's worker call right now - ensure() reads it with no lock
     * a caller here shares, and a caller that frees a superseded buffer
     * does so as soon as this returns (plug.h's reload() comment). Waiting
     * out any in-flight worker call before superseding it is what makes
     * that free safe rather than a race. @req PLG-50 */
    cap_wasm_quiesce();
    s_bytes = bytes;
    s_len = len;
    s_swap = true;
    ESP_LOGW(TAG, "the module is now %s (%u bytes); it opens at the next view",
             bytes ? "bytes a caller supplied" : "the one this image carries",
             (unsigned) (bytes ? len : (size_t) (mod_wasm_end - mod_wasm_start)));
    return ESP_OK;
}

static esp_err_t init(void)
{
    /* Only the import table here. Opening the module at boot would hold its
     * linear memory for the life of the image, which is the cost this design
     * exists to avoid. */
    return cap_wasm_host(HOSTS, sizeof(HOSTS) / sizeof(HOSTS[0]));
}

static const char *view(void)
{
    if (!ensure()) {
        return BROKEN_VIEW;
    }
    /* Deliberately no flush() here: view() is called from inside the render
     * path, so calling plug_refresh() would re-enter it. A module that asks to
     * redraw while being asked for its document gets that redraw on its next
     * tick, which is one frame later and is the only safe answer. */
    const char *doc = cap_wasm_call_text(s_app, "plug_view");
    if (!doc) {
        /* Either it trapped or it pointed outside itself; ensure() will have
         * seen the flag by the next call, and there is a screen to fill now. */
        return BROKEN_VIEW;
    }
    return doc;
}

static void event(const char *verb)
{
    if (!verb || !ensure()) {
        return;
    }
    cap_wasm_call_with_text(s_app, "plug_event", verb);
    flush();
}

static void stop(void)
{
    drop();
    /* Not s_broken: a module that failed to open is not going to open because
     * the screen changed, and retrying it on every entry would turn one loud
     * failure into an endless quiet one. Different bytes do clear it, in
     * ensure(), because different bytes are a reason to try again. */
}

static void tick(void)
{
    if (!ensure()) {
        return;
    }
    cap_wasm_call_void(s_app, "plug_tick");
    flush();
}

const plug_api_t wasm_host_api = {
    .init   = init,
    .view   = view,
    .event  = event,
    .stop   = stop,
    .tick   = tick,
    /* wasm_host_module() already has exactly plug.h's reload signature and
     * ownership contract - it is the function plug.h's comment describes,
     * not a wrapper around it. @req PLG-50 */
    .reload = wasm_host_module,
};
