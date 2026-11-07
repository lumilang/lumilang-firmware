/*
 * The clock, hosted. Four entry points in, five exports out.
 *
 * There is no clock in this file and no strftime. What is here is the
 * translation between plug_api_t and the module's exports, plus the import
 * table - which is where `time` stops being a capability only linked plugins
 * can reach. The three `time` entries come from the capability itself
 * (cap_time_wasm.h); this file adds plug.h's outward half and nothing more.
 *
 * An import does not run on the thread that called into the module: cap_wasm
 * marshals every call onto one worker while the calling task waits in a
 * semaphore (cap_wasm.c has the argument, and calculator_wasm.c has what it
 * looks like on a panel). So h_refresh below records what was asked for, and
 * flush() calls plug_refresh() back on the calling task. cap_time_sync() is
 * called from init() for the other half of the same rule - it starts lwIP's
 * SNTP client, which is not worker-thread work. requirements/PLG-62.md is
 * where that reasoning lives; it is not repeated at each site.
 */
/* @req PLG-62 */
/* @req PLG-38 */
/* @req PLG-35 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cap_time.h"
#include "cap_time_wasm.h"
#include "cap_wasm.h"
#include "esp_log.h"
#include "esp_system.h"
#include "plug.h"

static const char *TAG = "clock.wasm";

/* Built from clockmod.c by wasi-sdk; see CMakeLists.txt. */
extern const uint8_t clockmod_wasm_start[] asm("_binary_clockmod_wasm_start");
extern const uint8_t clockmod_wasm_end[]   asm("_binary_clockmod_wasm_end");

/* The interpreter's own stack in native RAM, not the module's stack inside its
 * linear memory. calculator-wasm swept 1024 against a module whose deepest call
 * is plug_event; this module's deepest is plug_tick through three imports with
 * no recursion, so it is the same number for a shallower tree rather than a
 * second figure to keep honest. cap_wasm sizes one shared execution environment
 * to the largest stack asked for, so this is what every resident module costs
 * while one is open. */
#define MODULE_STACK 1024
#define MODULE_HEAP  0

/* clockmod.c hard-codes these three. If the enum is ever reordered the module
 * reads the wrong sentence off the glass and nothing fails; this fails the
 * build instead. */
_Static_assert(CAP_TIME_UNASKED == 0 && CAP_TIME_WAITING == 1 &&
               CAP_TIME_SYNCED == 2,
               "clockmod.c's TIME_* wire values are cap_time_state_t's");

static cap_wasm_app_t *s_app;
static bool            s_broken;   /* it faulted, or it would not open */
static bool            s_armed;
static bool            s_reported; /* @@CLOCKWASM is one line per boot */

/* ------------------------------------------------------------ the imports */

/* The module's state document, which is `{"time":"..","note":".."}` and at
 * most 68 bytes - clockmod.c's build() has the arithmetic. */
static char s_note[80];
static bool s_want_refresh;

static void h_refresh(const char *state_json)
{
    snprintf(s_note, sizeof(s_note), "%s", state_json ? state_json : "");
    s_want_refresh = true;
}

/* The whole of this module's reach: plug.h's outward half, and `time`. */
static const cap_wasm_host_t HOSTS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) h_refresh },
    CAP_TIME_WASM_HOSTS,
};

/* Back on the calling task, once the module has returned. */
static void flush(void)
{
    if (!s_want_refresh) {
        return;
    }
    s_want_refresh = false;
    if (!s_reported) {
        /* The first document the module built, once: it was assembled inside
         * the module out of what the three `time` imports answered, so a boot
         * that prints it has shown the capability crossing the sandbox rather
         * than the host talking to itself. test_qemu.py asserts it. */
        s_reported = true;
        printf("@@CLOCKWASM %s\n", s_note);
    }
    plug_refresh(s_note);
}

/* Shown instead of the face when the module is not answering. A real LumiLang
 * document, because a panel that fails to parse its fallback has failed twice
 * (DEV-9, PLG-16). */
static const char BROKEN_VIEW[] =
    "{\"lumilang\":1,\"id\":\"clock_stopped\",\"root\":{\"type\":\"col\",\"width\":\"fill\","
    "\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"label\",\"id\":\"clock_stopped_title\",\"text\":\"clock stopped\","
    "\"class\":\"big\"}]},"
    "\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"muted\"}}}";

static void drop(void)
{
    if (s_app) {
        size_t before = esp_get_free_heap_size();
        cap_wasm_close(s_app);
        s_app = NULL;
        size_t after = esp_get_free_heap_size();
        /* The close side of the open below. Whether a whole linear memory
         * comes back is the claim PLG-15 turns PLG-12's note into, and it is
         * only a claim if nothing measures it. */
        printf("@@CLOCKMEM {\"closed\":true,\"freed\":%d,\"free\":%u}\n",
               (int) after - (int) before, (unsigned) after);
    }
}

static bool ensure(void)
{
    if (s_broken) {
        return false;
    }
    if (s_app) {
        if (!cap_wasm_faulted(s_app)) {
            return true;
        }
        ESP_LOGE(TAG, "the module faulted — showing that instead of the face");
        drop();
        s_broken = true;
        return false;
    }
    size_t len = (size_t) (clockmod_wasm_end - clockmod_wasm_start);
    size_t before = esp_get_free_heap_size();
    s_app = cap_wasm_open(clockmod_wasm_start, len, MODULE_STACK, MODULE_HEAP);
    size_t after = esp_get_free_heap_size();
    /* What the WASM-hosted delivery of this plugin costs in RAM, at the one
     * moment it means something (PLG-60). It is not the composed mode's
     * number, which is a link-time delta. */
    printf("@@CLOCKMEM {\"module\":%u,\"open\":%s,\"before\":%u,\"after\":%u,"
           "\"cost\":%d}\n",
           (unsigned) len, s_app ? "true" : "false", (unsigned) before,
           (unsigned) after, (int) before - (int) after);
    if (!s_app) {
        ESP_LOGE(TAG, "the module would not open (%u bytes)", (unsigned) len);
        s_broken = true;
        return false;
    }
    bool ok = false;
    int32_t rc = cap_wasm_call_int(s_app, "plug_init", &ok);
    if (!ok || rc != 0) {
        ESP_LOGE(TAG, "plug_init said %ld (ok=%d)", (long) rc, (int) ok);
        drop();
        s_broken = true;
        return false;
    }
    return true;
}

static esp_err_t init(void)
{
    /* Ask what time it is: idempotent, nearly always a no-op because the
     * application asked at boot, and on the ordinary task rather than through
     * an import. Only the import table otherwise - opening the module here
     * would hold its linear memory for the life of the image, which is the
     * cost this design exists to avoid. */
    cap_time_sync();
    return cap_wasm_host(HOSTS, sizeof(HOSTS) / sizeof(HOSTS[0]));
}

static const char *view(void)
{
    if (!ensure()) {
        return BROKEN_VIEW;
    }
    /* No flush() here: view() is called from inside the render path, so
     * plug_refresh() would re-enter it. A module that asks to redraw while
     * being asked for its document gets that redraw one frame later. */
    plug_doc_reader_t *r = plug_view_read_begin();   /* parsed out of the module's memory, not copied */
    bool called = cap_wasm_call_bytes(s_app, "plug_view", plug_doc_sink, r);
    const char *doc = plug_view_read(r);
    return called && doc ? doc : BROKEN_VIEW;
}

static void tick(void)
{
    /* A minute is the resolution on the glass and a second is what keeps the
     * turn of a minute from being up to a minute late - clock_face.c's own
     * rate, armed from the task that may call plug_every(). */
    if (!s_armed) {
        s_armed = true;
        plug_every(1000);
    }
    if (!ensure()) {
        return;
    }
    cap_wasm_call_void(s_app, "plug_tick");
    flush();
}

static void stop(void)
{
    drop();
    s_armed = false;
    /* Not s_broken: a module that failed to open is not going to open because
     * the screen changed. */
}

const plug_api_t clock_face_wasm_api = {
    .init = init,
    .view = view,
    .stop = stop,
    .tick = tick,
};
