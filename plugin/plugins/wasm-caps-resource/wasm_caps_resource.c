/*
 * The native half of capsresource.c: a stand-in for an https/websocket shim
 * built on cap_wasm_async.h - "open" mallocs a resource and starts a task
 * that holds it for a moment before answering, "poll"/"result" read the
 * answer back the way a module's tick() would, and "close" is the module's
 * own cleanup path. wasm_conformance.c's "resource" check does not go
 * through this file at all (see wasm-caps-probe's own header for why); it is
 * what a composed image would run if this plugin were ever put in a set,
 * which - like wasm-add and wasm-caps-probe - it is not.
 */
/* @req PLG-38 */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cap_wasm.h"
#include "cap_wasm_async.h"
#include "esp_log.h"
#include "esp_system.h"
#include "plug.h"

static const char *TAG = "wasm-caps-resource";

extern const uint8_t capsresource_wasm_start[] asm("_binary_capsresource_wasm_start");
extern const uint8_t capsresource_wasm_end[]   asm("_binary_capsresource_wasm_end");

#define APP_STACK   1024
#define APP_HEAP    0
#define WORK_STACK  16384
#define RESOURCE_BYTES 256

static cap_wasm_app_t   *s_app;
static cap_wasm_async_t *s_job;

/* The blocking half, on its own task. A real https/websocket shim would call
 * cap_https_post()/cap_ws_recv() here instead of sleeping; what matters for
 * this stand-in is that it takes real time and holds a real resource for
 * the length of it. */
static void work(cap_wasm_async_t *job, void *ctx)
{
    (void) ctx;
    usleep(50000);   /* 50 ms: enough to be "still running" to any caller
                        that checks within the same tick, nothing a person
                        would notice. */
    cap_wasm_async_done(job, true, "ok");
}

static int32_t h_res_open(void)
{
    void *resource = malloc(RESOURCE_BYTES);
    if (!resource) {
        return 0;
    }
    s_job = cap_wasm_async_start(cap_wasm_current_app(), work, NULL,
                                 resource, free, WORK_STACK);
    if (!s_job) {
        free(resource);
        return 0;
    }
    return 1;
}

static int32_t h_res_poll(void)
{
    return cap_wasm_async_poll(s_job);
}

static int32_t h_res_result(char *buf, uint32_t cap)
{
    return cap_wasm_async_result(s_job, buf, cap);
}

static void h_res_close(void)
{
    cap_wasm_async_close(cap_wasm_current_app(), s_job);
    s_job = NULL;
}

static const cap_wasm_host_t HOSTS[] = {
    { "res_open",   CAP_WASM_HOST_I,   (void *) h_res_open   },
    { "res_poll",   CAP_WASM_HOST_I,   (void *) h_res_poll   },
    { "res_result", CAP_WASM_HOST_BUF, (void *) h_res_result },
    { "res_close",  CAP_WASM_HOST_V,   (void *) h_res_close  },
};

static char s_view[128];

static esp_err_t init(void)
{
    cap_wasm_up();
    cap_wasm_host(HOSTS, sizeof(HOSTS) / sizeof(HOSTS[0]));

    s_app = cap_wasm_open(capsresource_wasm_start,
                          (size_t) (capsresource_wasm_end - capsresource_wasm_start),
                          APP_STACK, APP_HEAP);
    bool ok = false;
    int32_t opened = cap_wasm_call_int(s_app, "do_open", &ok);
    ESP_LOGI(TAG, "do_open() = %ld (ok=%d)", (long) opened, (int) ok);
    snprintf(s_view, sizeof(s_view),
             "{\"lumilang\":1,\"id\":\"wasmcapsresource\","
             "\"root\":{\"type\":\"label\",\"id\":\"wasm_res_result\","
             "\"text\":\"resource opened: %d\"}}", (int) opened);
    return ESP_OK;
}

static const char *view(void)
{
    return s_view;
}

static void stop(void)
{
    /* The discipline this plugin exists to demonstrate: a well-behaved
     * module closes what it opened before it stops. cap_wasm's registry is
     * the backstop for when this does not happen, not a replacement for it. */
    if (s_app) {
        cap_wasm_call_void(s_app, "do_close");
        cap_wasm_close(s_app);
        s_app = NULL;
    }
}

const plug_api_t wasm_caps_resource_api = {
    .init = init,
    .view = view,
    .stop = stop,
};
