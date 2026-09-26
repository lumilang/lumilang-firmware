/*
 * The native half of capsprobe.c: wire the module's three imports to real C
 * functions and read back what it computed.
 *
 * This mirrors wasm-add's own wasm_add.c - a module built for measurement
 * rather than for a screen - because PLG-38's shapes need the same proof
 * wasm-add gave PLG-12's: not "the design should work" but "a real WAMR
 * instance, given these imports, calls this module and gets back what the
 * host functions actually returned." plugin/test/wasm_conformance.c is where
 * that is asserted as a check; this file is what a composed image would run
 * if this plugin were ever put in a set, which - like wasm-add - it is not.
 */
/* @req PLG-38 */
#include <stdio.h>
#include <string.h>

#include "cap_wasm.h"
#include "esp_log.h"
#include "esp_system.h"
#include "plug.h"

static const char *TAG = "wasm-caps-probe";

/* Built from capsprobe.c by wasi-sdk; see CMakeLists.txt. */
extern const uint8_t capsprobe_wasm_start[] asm("_binary_capsprobe_wasm_start");
extern const uint8_t capsprobe_wasm_end[]   asm("_binary_capsprobe_wasm_end");

#define APP_STACK 1024
#define APP_HEAP  0

/* The three host functions, in the same three shapes the module imports.
 * What each answers is arbitrary - this file exists to prove the value
 * crosses the boundary, not to mean anything - so the numbers are picked to
 * make a wrong wire-up show up as a wrong sum rather than as a coincidence. */
static int32_t h_probe_i(void)
{
    return 7;
}

static int32_t h_probe_si(const char *s)
{
    return (s && !strcmp(s, "probe")) ? 11 : -1;
}

static const char PROBE_TEXT[] = "hi";   /* 'h'+'i' = 104+105 = 209 */

static int32_t h_probe_buf(char *buf, uint32_t cap)
{
    size_t n = sizeof(PROBE_TEXT) - 1;
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(buf, PROBE_TEXT, n);
    buf[n] = '\0';
    return (int32_t) n;
}

static const cap_wasm_host_t HOSTS[] = {
    { "probe_i",   CAP_WASM_HOST_I,   (void *) h_probe_i   },
    { "probe_si",  CAP_WASM_HOST_SI,  (void *) h_probe_si  },
    { "probe_buf", CAP_WASM_HOST_BUF, (void *) h_probe_buf },
};

static char s_view[256];

static esp_err_t init(void)
{
    cap_wasm_up();
    cap_wasm_host(HOSTS, sizeof(HOSTS) / sizeof(HOSTS[0]));

    cap_wasm_app_t *app = cap_wasm_open(capsprobe_wasm_start,
                                        (size_t) (capsprobe_wasm_end - capsprobe_wasm_start),
                                        APP_STACK, APP_HEAP);
    bool ok = false;
    /* 2 + 3 + probe_i()=7 + probe_si("probe")=11 + sum("hi")=209 = 232 */
    int32_t sum = cap_wasm_call_i32(app, "probe_sum", 2, 3, &ok);
    printf("@@WASMCAPS {\"sum\":%d,\"ok\":%s,\"want\":232}\n",
           (int) sum, ok && sum == 232 ? "true" : "false");
    if (!ok || sum != 232) {
        ESP_LOGE(TAG, "the value-returning imports did not round-trip "
                     "(got %ld, wanted 232)", (long) sum);
    }
    snprintf(s_view, sizeof(s_view),
             "{\"lumilang\":1,\"id\":\"wasmcapsprobe\","
             "\"root\":{\"type\":\"label\",\"id\":\"wasm_caps_result\","
             "\"text\":\"caps probe = %d\"}}", (int) sum);
    cap_wasm_close(app);
    return ESP_OK;
}

static const char *view(void)
{
    return s_view;
}

const plug_api_t wasm_caps_probe_api = {
    .init = init,
    .view = view,
};
