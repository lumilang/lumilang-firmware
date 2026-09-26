/*
 * Phase 1 of the WebAssembly plugin path, and its kill criterion.
 *
 * Three questions, in the order that decides whether any of the rest is worth
 * building: does a module the firmware never compiled load and return a right
 * answer, what does the runtime cost in flash, and does the memory come back
 * when the app is closed. The third is the one that decides the architecture.
 * Apps are opened and closed rather than all resident, and that is the only
 * reason a few hundred kilobytes of heap is enough for a plugin system at all;
 * if close() does not return the memory then the design has a leak that a
 * panel on a wall finds within a week, and the numbers below are printed
 * rather than asserted against a threshold because at this stage the point is
 * to learn them.
 *
 * The flash cost is not measured here. It falls out of the composer: an image
 * with this plugin against an image with none is the runtime plus this file.
 */
/* @req PLG-12 */
#include <stdio.h>

#include "cap_wasm.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_log.h"
#include "plug.h"

static const char *TAG = "wasm-add";

/* Built from add.c by wasi-sdk; see CMakeLists.txt. */
extern const uint8_t add_wasm_start[] asm("_binary_add_wasm_start");
extern const uint8_t add_wasm_end[]   asm("_binary_add_wasm_end");

/* The app heap is what a module's own malloc() would allocate from, carved out
 * of the end of its linear memory. This module has no libc and never
 * allocates, and asking for one anyway fails outright — WAMR places the heap
 * header at the end of a memory this module barely has, and instantiate
 * refused with "heap init struct buf not 8-byte aligned". Zero is both correct
 * and the honest floor for what an app costs. */
/* The interpreter stack is the same 1024 the calculator settled on. add() is
 * one frame deep and would run in a tenth of that, but cap_wasm keeps one
 * execution environment for every open app and grows it to the largest stack
 * any of them asked for; asking for less than the calculator saves nothing
 * and asking for more would cost every module the difference. */
#define APP_STACK 1024
#define APP_HEAP  0

static char s_view[512];

static esp_err_t init(void)
{
    /* Four measurements, because they answer different questions. idle to
     * ready is what the runtime costs whether or not anything runs; ready to
     * open is what one app instance costs; and ready minus after_close is the
     * number that decides the architecture, because apps are opened and closed
     * all day and anything that does not come back is a leak a wall-mounted
     * panel will find within a week. */
    size_t idle = esp_get_free_heap_size();
    cap_wasm_up();
    size_t ready = esp_get_free_heap_size();

    cap_wasm_app_t *app = cap_wasm_open(add_wasm_start,
                                        (size_t) (add_wasm_end - add_wasm_start),
                                        APP_STACK, APP_HEAP);
    size_t open = esp_get_free_heap_size();
    bool ok = false;
    int32_t sum = cap_wasm_call_i32(app, "add", 2, 3, &ok);

    printf("@@WASM {\"add\":%d,\"ok\":%s,\"module_bytes\":%u}\n",
           (int) sum, ok && sum == 5 ? "true" : "false",
           (unsigned) (add_wasm_end - add_wasm_start));

    /* Now break it on purpose, and keep going. A trap inside a module is
     * caught by the runtime, ends the call, and marks the app; the panel does
     * not reboot, this task does not die, and the memory below still comes
     * back. That is the whole of what "contained" is worth, and it is asserted
     * on the emulator by plugin/test/test_qemu.py rather than assumed. */
    bool trap_ok = true;
    (void) cap_wasm_call_i32(app, "boom", 1, 0, &trap_ok);
    bool faulted = cap_wasm_faulted(app);
    /* And a second call into a faulted app is refused rather than attempted,
     * because a module that stopped half way through changing its own state
     * has nothing useful left to say. */
    bool again_ok = true;
    (void) cap_wasm_call_i32(app, "add", 2, 3, &again_ok);
    printf("@@WASMTRAP {\"trapped\":%s,\"faulted\":%s,\"refused_after\":%s,"
           "\"panel_alive\":true}\n",
           trap_ok ? "false" : "true", faulted ? "true" : "false",
           again_ok ? "false" : "true");

    cap_wasm_close(app);
    size_t closed = esp_get_free_heap_size();

    /* The third number is the one that matters. idle minus after_close is the
     * memory an open-and-close cycle did not give back. */
    printf("@@WASMMEM {\"idle\":%u,\"ready\":%u,\"open\":%u,"
           "\"after_close\":%u,\"runtime_bytes\":%d,\"instance_bytes\":%d,"
           "\"leaked\":%d}\n",
           (unsigned) idle, (unsigned) ready, (unsigned) open, (unsigned) closed,
           (int) idle - (int) ready, (int) ready - (int) open,
           (int) ready - (int) closed);
    fflush(stdout);

    snprintf(s_view, sizeof(s_view),
             "{\"lumilang\":1,\"id\":\"wasmadd\","
             "\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"fg\"},"
             "\"sub\":{\"font\":\"label\",\"color\":\"muted\"}},"
             "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
             "\"justify\":\"center\",\"align\":\"center\",\"gap\":6,"
             "\"children\":["
             "{\"type\":\"label\",\"id\":\"wasm_result\",\"text\":\"2 + 3 = %d\","
             "\"class\":\"big\"},"
             "{\"type\":\"label\",\"id\":\"wasm_note\",\"text\":\"computed in "
             "wasm\",\"class\":\"sub\"}]}}",
             (int) sum);

    if (!ok) {
        ESP_LOGE(TAG, "the module did not run");
    }
    return ESP_OK;
}

static const char *view(void)
{
    return s_view;
}

const plug_api_t wasm_add_api = {
    .init = init,
    .view = view,
};
