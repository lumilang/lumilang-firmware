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

#include "cap_wasm.h"
#include "esp_log.h"
#include "esp_system.h"
#include "plug.h"

static const char *TAG = "calc.wasm";

extern const uint8_t calc_wasm_start[] asm("_binary_calc_wasm_start");
extern const uint8_t calc_wasm_end[]   asm("_binary_calc_wasm_end");

/* The interpreter's own stack. No app heap at all: the module allocates
 * nothing, and a verb arrives in a buffer the module names rather than one the
 * host allocates inside it - which is what lets this run in a single 64 KiB
 * linear memory. */
#define MODULE_STACK 8192
#define MODULE_HEAP  0

static cap_wasm_app_t *s_app;
static bool            s_broken;   /* it faulted, or it would not open */

/* The outward half of plug.h, as the two functions this module imports. They
 * are plain C and take a string the runtime has already bounds-checked; the
 * module never sees an address of ours and we never see one of its. */
static void h_refresh(const char *state_json) { plug_refresh(state_json); }
static void h_home(void)                      { plug_home(); }

static const cap_wasm_host_t HOSTS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) h_refresh },
    { "plug_home",    CAP_WASM_HOST_V, (void *) h_home    },
};

/* Shown instead of the keypad when the module is not answering. It is a real
 * LumiLang document because a panel that fails to parse its fallback has failed
 * twice. */
static const char BROKEN_VIEW[] =
    "{\"lumilang\":1,\"id\":\"calc_stopped\",\"root\":{\"t\":\"col\",\"w\":\"fill\","
    "\"h\":\"fill\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"t\":\"label\",\"id\":\"calc_stopped_title\",\"text\":\"calculator stopped\","
    "\"s\":\"big\"}]},"
    "\"styles\":{\"big\":{\"font\":\"lg\",\"color\":\"muted\"}}}";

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
}

static void stop(void)
{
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
}

const plug_api_t calculator_wasm_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
