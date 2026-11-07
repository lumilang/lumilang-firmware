/*
 * The calculator, hosted. Five entry points in, five exports out.
 *
 * There is no arithmetic in this file. Everything the plugin does happens
 * inside the module; what is here is the translation between plug_api_t and
 * the module's exports, and the decision about who owns what crosses it.
 *
 * The module is opened lazily and closed by stop(), which is the lifecycle
 * PLG-15 asks about and the one a linked plugin does not have. A linked
 * calculator costs its bytes from boot to power-off; this one costs nothing
 * until its view is asked for and gives the whole linear memory back when the
 * screen moves on. view(), event() and tick() all re-open it if they have to,
 * so an app that was stopped and re-entered starts from zero the way the
 * original did - which is also exactly what the original's init() promised.
 *
 * What happens when the module misbehaves is the other half. cap_wasm catches
 * a trap, marks the app and refuses every later call into it, so a module that
 * faults cannot take the panel with it. This file is what makes that visible:
 * a faulted module renders a document that says so rather than disappearing,
 * because DEV-9 says the panel is never blank and PLG-16 says a failure names
 * a constraint rather than vanishing.
 */
/* @req PLG-12 */
/* @req PLG-16 */
/* @req PLG-2 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_wasm.h"
#include "esp_log.h"
#include "esp_system.h"
#include "plug.h"

static const char *TAG = "calc.wasm";

extern const uint8_t calc_wasm_start[] asm("_binary_calc_wasm_start");
extern const uint8_t calc_wasm_end[]   asm("_binary_calc_wasm_end");

/* The interpreter's own stack: the operand stack and call frames WAMR keeps in
 * native RAM while a call is running, nothing to do with the module's stack
 * inside its linear memory. Swept with calc-conformance in the QEMU lab: 512
 * bytes passes 20/20, 384 overflows in plug_event, 256 in plug_tick and 128 in
 * plug_view, so the deepest call the suite reaches needs between 385 and 512
 * bytes and 1024 is a two-times margin. It used to be 8192, which was a guess.
 * Since cap_wasm shares one execution environment between every open app and
 * sizes it to the largest stack asked for, this number is what every resident
 * module costs while one of them is open, not what this one costs by itself.
 *
 * No app heap at all: the module allocates nothing, and a verb arrives in a
 * buffer the module names rather than one the host allocates inside it -
 * which is what lets this run in a single page of linear memory. */
#define MODULE_STACK 1024
#define MODULE_HEAP  0

static cap_wasm_app_t *s_app;
static bool            s_broken;   /* it faulted, or it would not open */

/* The outward half of plug.h, as the two functions this module imports - and
 * the one place where hosting a plugin is genuinely different from linking it.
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
 * comes back empty forever.
 *
 * It is invisible to the conformance run, which is worth knowing about the
 * conformance run: hp_boot()'s renderer records a string and never touches
 * LVGL, so all twenty checks pass either way. This was found by cycling apps
 * on the emulator, not by testing behaviour.
 *
 * So an import records what was asked for and nothing else. flush() below
 * happens on the caller's own thread once the module has returned, which is
 * the UI task in every case that matters. The rule for anything added here is
 * therefore: a host import may compute, and may not call the core. */
#define NOTE_MAX 512
static char *s_note;            /* heap, from the import to the flush after it */
static bool s_want_home;
static bool s_hosted;           /* the import table is registered */

static void h_refresh(const char *state_json)
{
    const char *j = state_json ? state_json : "";
    size_t n = strnlen(j, NOTE_MAX - 1);
    char *note = malloc(n + 1);
    if (note) {
        memcpy(note, j, n);
        note[n] = '\0';
    }
    free(s_note);
    s_note = note;
}

static void h_home(void) { s_want_home = true; }

/* Back on the calling task. Order matters and matches the native plugin: a
 * verb that redraws redraws, and a verb that goes home goes home; the original
 * never does both for one verb, so neither does this. */
static void flush(void)
{
    if (s_note) {
        plug_refresh(s_note);
        free(s_note);
        s_note = NULL;
    }
    if (s_want_home) {
        s_want_home = false;
        /* This can close us, through stop(). Nothing below may touch s_app. */
        plug_home();
    }
}

static const cap_wasm_host_t HOSTS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) h_refresh },
    { "plug_home",    CAP_WASM_HOST_V, (void *) h_home    },
};

/* Shown instead of the keypad when the module is not answering. It is a real
 * LumiLang document because a panel that fails to parse its fallback has failed
 * twice. */
static const char BROKEN_VIEW[] =
    "{\"lumilang\":1,\"id\":\"calc_stopped\",\"root\":{\"type\":\"col\",\"width\":\"fill\","
    "\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"label\",\"id\":\"calc_stopped_title\",\"text\":\"calculator stopped\","
    "\"class\":\"big\"}]},"
    "\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"muted\"}}}";

static bool ensure(void)
{
    if (s_broken) {
        return false;
    }
    if (s_app) {
        if (!cap_wasm_faulted(s_app)) {
            return true;
        }
        /* It trapped. Let go of the instance so the memory comes back, and
         * remember, so this is reported once rather than every frame. */
        ESP_LOGE(TAG, "the module faulted — showing that instead of the keypad");
        cap_wasm_close(s_app);
        s_app = NULL;
        s_broken = true;
        return false;
    }
    /* The import table on first open, not at init: registering it brings the
     * runtime and its 12 KB worker up, and a calculator never opened needs
     * neither. */
    if (!s_hosted && cap_wasm_host(HOSTS, sizeof(HOSTS) / sizeof(HOSTS[0])) != ESP_OK) {
        ESP_LOGE(TAG, "the import table was refused");
        s_broken = true;
        return false;
    }
    s_hosted = true;
    size_t len = (size_t) (calc_wasm_end - calc_wasm_start);
    /* The numbers PLG-15 asks for, at the two moments they mean something.
     * Printed rather than asserted here; plugin/test/test_qemu.py is what
     * turns them into a check. */
    size_t before = esp_get_free_heap_size();
    s_app = cap_wasm_open(calc_wasm_start, len, MODULE_STACK, MODULE_HEAP);
    printf("@@CALCMEM {\"module\":%u,\"before\":%u,\"after\":%u,\"cost\":%d}\n",
           (unsigned) len, (unsigned) before, (unsigned) esp_get_free_heap_size(),
           (int) before - (int) esp_get_free_heap_size());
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

static esp_err_t init(void)
{
    /* Nothing here: ensure() brings the runtime up on first open, so a set
     * that never opens the calculator holds no runtime, worker or module. */
    return ESP_OK;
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
    plug_doc_reader_t *r = plug_view_read_begin();   /* parsed out of the module's memory, not copied */
    bool called = cap_wasm_call_bytes(s_app, "plug_view", plug_doc_sink, r);
    const char *doc = plug_view_read(r);
    return called && doc ? doc : BROKEN_VIEW;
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
    free(s_note);
    s_note = NULL;
    if (s_app) {
        size_t before = esp_get_free_heap_size();
        cap_wasm_close(s_app);
        s_app = NULL;
        /* Whether a whole linear memory comes back, which is the stronger
         * claim PLG-12's note says PLG-15 turns into for a module. */
        printf("@@CALCMEM {\"closed\":true,\"freed\":%d,\"free\":%u}\n",
               (int) esp_get_free_heap_size() - (int) before,
               (unsigned) esp_get_free_heap_size());
    }
    /* Not s_broken: a module that failed to open is not going to open because
     * the screen changed, and retrying it on every entry would turn one loud
     * failure into an endless quiet one. */
}

static void tick(void)
{
    if (!ensure()) {
        return;
    }
    cap_wasm_call_void(s_app, "plug_tick");
    flush();
}

const plug_api_t calculator_wasm_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
