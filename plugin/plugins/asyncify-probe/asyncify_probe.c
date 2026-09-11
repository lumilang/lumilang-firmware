/*
 * The native half: the verb that waits, and the tick loop that drives the
 * suspend/rewind cycle.
 *
 * What a plugin has to write is all here, and it is four calls: read the
 * module's unwind descriptor once at open; in the verb, either answer or
 * cap_wasm_suspend(); on the way back in, asyncify_start_rewind and then call
 * the export again. Three of the four are calls cap_wasm already had.
 *
 * probe_hello() is run twice from one instance through the same call sites -
 * once with the verb answering, once with it declining - because the
 * comparison is the check. requirements/PLG-64.md says why counting
 * suspensions is not.
 */
/* @req PLG-64 */
/* @req PLG-60 */
#include <stdio.h>

#include "cap_wasm.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "plug.h"

static const char *TAG = "asyncify-probe";

/* Built from probe.c by wasi-sdk and rewritten by wasm-opt; see CMakeLists.txt. */
extern const uint8_t probe_wasm_start[] asm("_binary_probe_wasm_start");
extern const uint8_t probe_wasm_end[]   asm("_binary_probe_wasm_end");

#define MODULE_STACK 1024
#define MODULE_HEAP  0

/* A second per wait, three waits. Long enough that a stalled panel would be
 * unmistakable and short enough for a QEMU case; nothing here changes with the
 * length, which is the point - the module is not resident while it waits. */
#define WAIT_MS 1000

static cap_wasm_app_t *s_app;
static bool s_armed, s_broken, s_done;

/* The module's asyncify descriptor, read once at open. */
static uint32_t s_unwind;

/* The two passes, and the only difference between them. */
static bool s_declining;

/* One wait in flight. */
static bool    s_suspended, s_rewinding;
static int64_t s_due_us;
static int32_t s_answer;

static int s_waits, s_suspensions, s_live_ok, s_live_tries;
static int32_t s_control, s_peak;
static int64_t s_started_us, s_in_module_us;
static bool s_cannot_suspend;

/* The document below is 359 characters with an empty %s, and `line` is at
 * most 63, so 424 is the ceiling. */
static char s_view[448];

/* ---- the verb that waits ---------------------------------------------- */

/*
 * Called twice per wait. The first call has no answer yet, so it suspends the
 * module and returns a value nobody reads - the frames that would have read it
 * are unwinding. The second happens during the rewind, when asyncify replays
 * the call stack down to this same call site; that one calls
 * cap_wasm_resumed() and returns the answer, which arrives in the module as
 * the value of the original call.
 *
 * A real capability verb tells the two apart by whether its own work has
 * finished. Here the host drives it, so a flag does.
 */
static int32_t h_wait(const char *what)
{
    (void) what;
    if (s_rewinding) {
        s_rewinding = false;
        cap_wasm_resumed();
        return s_answer;
    }
    /* Three answers on a cycle, so the control pass and the suspended pass
     * are asked the same three questions and a difference in the totals can
     * only be the suspension. */
    s_answer = 101 + (int32_t) (s_waits % 3);
    s_waits++;
    if (!s_declining) {
        return s_answer;              /* the control pass: same code, no wait */
    }
    s_due_us = esp_timer_get_time() + WAIT_MS * 1000;
    if (!cap_wasm_suspend(s_unwind)) {
        /* The one failure of the three that is loud: a module built without
         * --asyncify has no asyncify_start_unwind, cap_wasm says so, and the
         * verb has no choice but to answer now. Recorded rather than hidden,
         * because a probe that quietly degraded into the control pass would
         * report success. */
        s_cannot_suspend = true;
        return s_answer;
    }
    s_suspensions++;
    s_suspended = true;
    return 0;
}

/* The whole of this module's reach - and the fourth field is the only thing
 * anywhere that says this verb waits. */
static const cap_wasm_host_t HOSTS[] = {
    { "probe_wait", CAP_WASM_HOST_SI | CAP_WASM_BLOCKS, (void *) h_wait },
};
_Static_assert(sizeof(HOSTS) / sizeof(HOSTS[0]) <= CAP_WASM_MAX_HOSTS,
               "the import table is over cap_wasm's ceiling");

/* ---- the screen ------------------------------------------------------- */

static void draw(const char *line)
{
    snprintf(s_view, sizeof(s_view),
             "{\"lumilang\":1,\"id\":\"asyncprobe\","
             "\"styles\":{\"big\":{\"font\":\"lg\",\"color\":\"fg\"},"
             "\"sub\":{\"font\":\"sm\",\"color\":\"muted\"}},"
             "\"root\":{\"t\":\"col\",\"w\":\"fill\",\"h\":\"fill\","
             "\"justify\":\"center\",\"align\":\"center\",\"gap\":6,"
             "\"children\":["
             "{\"t\":\"label\",\"id\":\"async_result\",\"text\":\"%s\","
             "\"s\":\"big\"},"
             "{\"t\":\"label\",\"id\":\"async_note\",\"text\":\"a module that "
             "waits without stalling the panel\",\"s\":\"sub\"}]}}",
             line);
}

/* ---- the module ------------------------------------------------------- */

static bool ensure(void)
{
    if (s_broken) {
        return false;
    }
    if (s_app) {
        if (!cap_wasm_faulted(s_app)) {
            return true;
        }
        ESP_LOGE(TAG, "the module faulted mid-cycle");
        s_broken = true;
        return false;
    }
    size_t len = (size_t) (probe_wasm_end - probe_wasm_start);
    size_t before = esp_get_free_heap_size();
    s_app = cap_wasm_open(probe_wasm_start, len, MODULE_STACK, MODULE_HEAP);
    size_t after = esp_get_free_heap_size();
    /* PLG-60: what this delivery mode costs in RAM, at the one moment it means
     * something. The asyncified module is what is measured, not the module
     * before the rewrite. */
    printf("@@ASYNCIFYMEM {\"module\":%u,\"open\":%s,\"cost\":%d,\"free\":%u}\n",
           (unsigned) len, s_app ? "true" : "false",
           (int) before - (int) after, (unsigned) after);
    if (!s_app) {
        ESP_LOGE(TAG, "the module would not open (%u bytes)", (unsigned) len);
        s_broken = true;
        return false;
    }
    bool ok = false;
    s_unwind = (uint32_t) cap_wasm_call_int(s_app, "probe_unwind_data", &ok);
    if (!ok || !s_unwind) {
        ESP_LOGE(TAG, "the module published no unwind buffer");
        s_broken = true;
        return false;
    }
    return true;
}

static void finish(int32_t got)
{
    if (!s_declining) {
        s_control = got;
        s_declining = true;
        s_waits = 0;
        s_started_us = esp_timer_get_time();
        return;
    }
    s_done = true;
    int64_t waited = esp_timer_get_time() - s_started_us;
    /* `same` is the claim. Everything else is how it was reached. */
    printf("@@ASYNCIFY {\"suspensions\":%d,\"waits\":%d,\"result\":%d,"
           "\"expect\":%d,\"same\":%s,\"unwind_buffer_peak\":%d,"
           "\"module_bytes\":%u}\n",
           s_suspensions, s_waits, (int) got, (int) s_control,
           got == s_control && !s_cannot_suspend ? "true" : "false",
           (int) s_peak, (unsigned) (probe_wasm_end - probe_wasm_start));
    printf("@@ASYNCIFYLIVE {\"answered_while_suspended\":%d,\"of\":%d,"
           "\"in_module_ms\":%d,\"waited_ms\":%d}\n",
           s_live_ok, s_live_tries,
           (int) (s_in_module_us / 1000), (int) (waited / 1000));
    fflush(stdout);
    if (got != s_control || s_cannot_suspend) {
        ESP_LOGE(TAG, "the suspended run answered %ld and the control %ld",
                 (long) got, (long) s_control);
    }
    char line[64];
    snprintf(line, sizeof(line), "%d, suspended %dx",
             (int) got, s_suspensions);
    draw(line);
    plug_refresh(s_view);
}

/* asyncify_get_state answers 1 while unwinding, and the module is not usable
 * again until asyncify_stop_unwind has been called. */
static void enter(void)
{
    int64_t t0 = esp_timer_get_time();
    bool ok = false;
    int32_t got = cap_wasm_call_i32(s_app, "probe_hello", 2, 3, &ok);
    s_in_module_us += esp_timer_get_time() - t0;
    if (!ok) {
        ESP_LOGE(TAG, "probe_hello did not run");
        s_broken = true;
        return;
    }
    bool sok = false;
    int32_t state = cap_wasm_call_int(s_app, "asyncify_get_state", &sok);
    if (sok && state == 1) {
        cap_wasm_call_void(s_app, "asyncify_stop_unwind");
        bool uok = false;
        int32_t used = cap_wasm_call_int(s_app, "probe_unwind_used", &uok);
        if (uok && used > s_peak) {
            s_peak = used;
        }
        return;
    }
    finish(got);
}

static void tick(void)
{
    if (!s_armed) {
        s_armed = true;
        plug_every(100);
    }
    if (s_done || !ensure()) {
        return;
    }
    if (s_suspended) {
        /* The module is logically blocked. Ask it something else anyway. */
        s_live_tries++;
        bool ok = false;
        int64_t t0 = esp_timer_get_time();
        int32_t live = cap_wasm_call_int(s_app, "probe_live", &ok);
        s_in_module_us += esp_timer_get_time() - t0;
        if (ok && live == 4242) {
            s_live_ok++;
        }
        if (esp_timer_get_time() < s_due_us) {
            return;
        }
        s_suspended = false;
        s_rewinding = true;
        bool rok = false;
        cap_wasm_call_i32(s_app, "asyncify_start_rewind", (int32_t) s_unwind,
                          0, &rok);
        if (!rok) {
            ESP_LOGE(TAG, "asyncify_start_rewind did not run");
            s_broken = true;
            return;
        }
    }
    enter();
}

static esp_err_t init(void)
{
    draw("waiting");
    return cap_wasm_host(HOSTS, sizeof(HOSTS) / sizeof(HOSTS[0]));
}

static const char *view(void)
{
    return s_view;
}

/* The screen changes hands and this app is closed; plug.c calls stop() and
 * calls tick() again if the user comes back.
 *
 * Every flag describing a wait IN FLIGHT is cleared, and that is the whole
 * reason this is longer than a close. The instance goes with the app, so on
 * the way back in `ensure()` opens a fresh one - and a fresh module has an
 * empty unwind buffer. Coming back with `s_suspended` still set would rewind
 * a module that never unwound, on frame data that is zeros. Whether that
 * traps or merely answers nonsense is not worth finding out. `s_control` and
 * the counters are not cleared: the next pass starts from the control again
 * because `s_declining` did. */
static void stop(void)
{
    if (s_app) {
        cap_wasm_close(s_app);
        s_app = NULL;
    }
    s_armed = false;
    s_suspended = false;
    s_rewinding = false;
    s_declining = false;
    s_waits = 0;
    s_suspensions = 0;
    s_live_ok = 0;
    s_live_tries = 0;
    s_in_module_us = 0;
}

const plug_api_t asyncify_probe_api = {
    .init = init,
    .view = view,
    .stop = stop,
    .tick = tick,
};
