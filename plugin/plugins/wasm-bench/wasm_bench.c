/*
 * How many modules fit, and what each one costs on the way in.
 *
 * Everything PLG-12 says about the price of a module was measured with one
 * module open. That is the right first number and the wrong last one: a panel
 * with three hosted apps and a hosted library has four instances resident,
 * and what decides whether the fourth opens is not the sum of their sizes but
 * the largest hole left in the heap after the first three. So this opens
 * modules until cap_wasm_open() says no, alternating the two kinds in the
 * repository so that neither is measured in isolation, and records the free
 * heap and the largest free block after every one. Then it closes them in an
 * order that is not the order they were opened in - the even ones backwards,
 * then the odd ones forwards - because a heap that only comes back in LIFO
 * order is a heap that will fragment under real use, and checks that both
 * numbers return to the byte.
 *
 * The other thing it measures is time. A module that is opened lazily and
 * closed on stop() (the calculator's lifecycle) pays load + instantiate +
 * plug_init every time its screen comes up, and whether that is a millisecond
 * or a hundred decides whether lazy is a policy or a stall. Medians of ten,
 * because the first open pays for whatever the runtime lazily sets up and the
 * emulator's clock is not smooth.
 *
 * It runs from init(), before anything is on screen, and prints; the emulator
 * harness decides. Nothing here asserts, so a run that finds fewer modules
 * than last time is a number in the log and not a boot loop.
 */
/* @req PLG-12 */
/* @req PLG-15 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_wasm.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "plug.h"

static const char *TAG = "wasm.bench";

/* The two modules, straight out of the components that embed them. */
extern const uint8_t add_wasm_start[]  asm("_binary_add_wasm_start");
extern const uint8_t add_wasm_end[]    asm("_binary_add_wasm_end");
extern const uint8_t calc_wasm_start[] asm("_binary_calc_wasm_start");
extern const uint8_t calc_wasm_end[]   asm("_binary_calc_wasm_end");

/* The same sizes the two plugins ask for, so that what is measured here is
 * what they cost and not a bench-only configuration of them. */
#define ADD_STACK  1024
#define CALC_STACK 1024

/* The calculator's imports have to resolve for it to instantiate, so a stub
 * table goes in first. calculator-wasm's own init() runs after this one
 * (libraries first, then apps) and registers the real handlers; WAMR keeps
 * the most recent registration in front, so the app on screen is unaffected
 * by what happens here. */
static void stub_refresh(const char *s) { (void) s; }
static void stub_home(void) {}

static const cap_wasm_host_t STUBS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) stub_refresh },
    { "plug_home",    CAP_WASM_HOST_V, (void *) stub_home    },
};

#define MAX_N 64
#define REPS  10

static int cmp64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *) a, y = *(const int64_t *) b;
    return x < y ? -1 : x > y;
}

static int64_t median(int64_t *v, size_t n)
{
    qsort(v, n, sizeof(v[0]), cmp64);
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

static size_t largest(void)
{
    return heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT);
}

/* Latency, calculator: open, plug_init, one plug_view, a second plug_view,
 * close. The first call after an open is also the call that creates the
 * shared execution environment when no app was resident before it, so the
 * second view is the warm number and the difference is that cost. */
static void latency_calc(void)
{
    int64_t t_open[REPS], t_init[REPS], t_view[REPS], t_view2[REPS], t_close[REPS];
    size_t len = (size_t) (calc_wasm_end - calc_wasm_start);
    size_t doc_len = 0;
    for (int i = 0; i < REPS; i++) {
        int64_t a = esp_timer_get_time();
        cap_wasm_app_t *app = cap_wasm_open(calc_wasm_start, len, CALC_STACK, 0);
        int64_t b = esp_timer_get_time();
        if (!app) {
            ESP_LOGE(TAG, "calculator would not open on rep %d", i);
            return;
        }
        bool ok = false;
        (void) cap_wasm_call_int(app, "plug_init", &ok);
        int64_t c = esp_timer_get_time();
        const char *doc = cap_wasm_call_text(app, "plug_view");
        int64_t d = esp_timer_get_time();
        const char *doc2 = cap_wasm_call_text(app, "plug_view");
        int64_t e = esp_timer_get_time();
        if (!ok || !doc || !doc2) {
            ESP_LOGE(TAG, "calculator did not answer on rep %d", i);
        } else {
            doc_len = strlen(doc2);
        }
        cap_wasm_close(app);
        int64_t f = esp_timer_get_time();
        t_open[i] = b - a;
        t_init[i] = c - b;
        t_view[i] = d - c;
        t_view2[i] = e - d;
        t_close[i] = f - e;
    }
    printf("@@WASMLAT {\"module\":\"calc\",\"bytes\":%u,\"open_us\":%d,"
           "\"init_us\":%d,\"view_us\":%d,\"view2_us\":%d,\"close_us\":%d,"
           "\"view_bytes\":%u,\"reps\":%d}\n",
           (unsigned) len, (int) median(t_open, REPS), (int) median(t_init, REPS),
           (int) median(t_view, REPS), (int) median(t_view2, REPS),
           (int) median(t_close, REPS), (unsigned) doc_len, REPS);
}

/* Latency, wasm-add: open, add(2,3), add(2,3) again, close. The add call is
 * the price of a call with nothing in it. */
static void latency_add(void)
{
    int64_t t_open[REPS], t_call[REPS], t_call2[REPS], t_close[REPS];
    size_t len = (size_t) (add_wasm_end - add_wasm_start);
    for (int i = 0; i < REPS; i++) {
        int64_t a = esp_timer_get_time();
        cap_wasm_app_t *app = cap_wasm_open(add_wasm_start, len, ADD_STACK, 0);
        int64_t b = esp_timer_get_time();
        if (!app) {
            ESP_LOGE(TAG, "wasm-add would not open on rep %d", i);
            return;
        }
        bool ok = false;
        int32_t sum = cap_wasm_call_i32(app, "add", 2, 3, &ok);
        int64_t c = esp_timer_get_time();
        bool ok2 = false;
        int32_t sum2 = cap_wasm_call_i32(app, "add", 2, 3, &ok2);
        int64_t d = esp_timer_get_time();
        if (!ok || sum != 5 || !ok2 || sum2 != 5) {
            ESP_LOGE(TAG, "add said %ld then %ld on rep %d", (long) sum, (long) sum2, i);
        }
        cap_wasm_close(app);
        int64_t e = esp_timer_get_time();
        t_open[i] = b - a;
        t_call[i] = c - b;
        t_call2[i] = d - c;
        t_close[i] = e - d;
    }
    printf("@@WASMLAT {\"module\":\"add\",\"bytes\":%u,\"open_us\":%d,"
           "\"call_us\":%d,\"call2_us\":%d,\"close_us\":%d,\"reps\":%d}\n",
           (unsigned) len, (int) median(t_open, REPS), (int) median(t_call, REPS),
           (int) median(t_call2, REPS), (int) median(t_close, REPS), REPS);
}

/* Open until refused, close out of order, check the heap is whole again. Each
 * instance is exercised after opening - add, or plug_init and then plug_view -
 * so that what is counted is an app that has done what apps do, including the
 * copy of its document that cap_wasm keeps for it, and not one that merely
 * instantiated. The first run of this called plug_init alone and reported
 * eleven resident calculators of which four could not render: their views
 * were the first thing to ask the exhausted heap for a buffer. */
static void fill(void)
{
    static cap_wasm_app_t *apps[MAX_N];
    size_t free0 = esp_get_free_heap_size();
    size_t big0 = largest();
    size_t add_len = (size_t) (add_wasm_end - add_wasm_start);
    size_t calc_len = (size_t) (calc_wasm_end - calc_wasm_start);
    int n = 0;

    printf("@@WASMN {\"i\":0,\"kind\":\"none\",\"free\":%u,\"largest\":%u,\"ok\":true}\n",
           (unsigned) free0, (unsigned) big0);
    for (; n < MAX_N; n++) {
        bool is_add = (n % 2) == 0;
        cap_wasm_app_t *app = is_add
            ? cap_wasm_open(add_wasm_start, add_len, ADD_STACK, 0)
            : cap_wasm_open(calc_wasm_start, calc_len, CALC_STACK, 0);
        bool ok = app != NULL;
        if (ok) {
            bool called = false;
            if (is_add) {
                ok = cap_wasm_call_i32(app, "add", 2, 3, &called) == 5 && called;
            } else {
                ok = cap_wasm_call_int(app, "plug_init", &called) == 0 && called
                     && cap_wasm_call_text(app, "plug_view") != NULL;
            }
        }
        printf("@@WASMN {\"i\":%d,\"kind\":\"%s\",\"free\":%u,\"largest\":%u,\"ok\":%s}\n",
               n + 1, is_add ? "add" : "calc", (unsigned) esp_get_free_heap_size(),
               (unsigned) largest(), ok ? "true" : "false");
        if (!ok) {
            if (app) {
                cap_wasm_close(app);
            }
            break;
        }
        apps[n] = app;
    }

    /* Every instance is still callable with all of them resident: the last
     * one opened is not the only one that works. */
    int alive = 0;
    for (int i = 0; i < n; i++) {
        bool called = false;
        if (i % 2 == 0) {
            alive += cap_wasm_call_i32(apps[i], "add", 2, 3, &called) == 5 && called;
        } else {
            alive += cap_wasm_call_text(apps[i], "plug_view") != NULL;
        }
    }

    /* Evens backwards, then odds forwards. */
    for (int i = (n - 1) & ~1; i >= 0; i -= 2) {
        cap_wasm_close(apps[i]);
    }
    for (int i = 1; i < n; i += 2) {
        cap_wasm_close(apps[i]);
    }
    size_t free1 = esp_get_free_heap_size();
    size_t big1 = largest();
    printf("@@WASMNDONE {\"n\":%d,\"alive\":%d,\"free_before\":%u,\"largest_before\":%u,"
           "\"free_after\":%u,\"largest_after\":%u,\"exact\":%s}\n",
           n, alive, (unsigned) free0, (unsigned) big0, (unsigned) free1,
           (unsigned) big1, (free0 == free1 && big0 == big1) ? "true" : "false");
}

static esp_err_t init(void)
{
    if (cap_wasm_host(STUBS, sizeof(STUBS) / sizeof(STUBS[0])) != ESP_OK) {
        return ESP_FAIL;
    }
    latency_calc();
    latency_add();
    fill();
    fflush(stdout);
    return ESP_OK;
}

static const char *view(void) { return NULL; }   /* a library, not a screen */

const plug_api_t wasm_bench_api = {
    .init  = init,
    .view  = view,
    .event = NULL,
    .stop  = NULL,
    .tick  = NULL,
};
