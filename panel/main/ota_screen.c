/* The glass while an update writes: the document and what LumiLang keeps for it go, one label says how far the
 * write got, and a failure is said for 3 s before the view comes back. Only ota_screen_service() touches the
 * glass. In a boot that only receives an update, that screen is the first one and its end is a restart. @req OTA-14
 * @req OTA-23 */
#include "ota_screen.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "lumilang.h"
#include "panel.h"
#include "panel_gesture.h"
#include "plug.h"

static const char *TAG = "ota.screen";

#define WAIT_MS 3000
#define FAILED_MS 3000
#define STALL_MS 120000         /* an update this long without progress is over: a push whose sender went away */
#define EPD_STEP 50             /* e-paper: 0, 50 and 100 %, each a refresh */

enum { IDLE, SHOWN, FAILED };

static atomic_bool s_updating, s_cleared;
static atomic_int s_percent;
static atomic_uint s_heard_ms;                /* when progress last arrived */
static const char *_Atomic s_why;

static int s_phase;                          /* UI task only from here down */
static bool s_app_was_up, s_measured, s_receive_only;
static uint32_t s_restore_ms;

typedef struct { size_t internal, largest, external; } memory_t;
static memory_t s_before;

static memory_t memory_now(void)
{
    return (memory_t) {
        .internal = lumilang_port_mem_free(LUMILANG_MEM_INTERNAL),
        .largest = lumilang_port_mem_largest(LUMILANG_MEM_INTERNAL),
        .external = lumilang_port_mem_free(LUMILANG_MEM_CACHE),
    };
}

static uint32_t now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

bool ota_screen_begin(void)
{
    atomic_store(&s_why, NULL);
    atomic_store(&s_percent, 0);
    atomic_store(&s_heard_ms, now_ms());
    if (PANEL_OTA_RECEIVE && atomic_load(&s_updating) && atomic_load(&s_cleared)) return true;   /* a boot that only receives shows it already */
    atomic_store(&s_cleared, false);
    atomic_store(&s_updating, true);
    for (int waited = 0; waited < WAIT_MS && !atomic_load(&s_cleared); waited += 10) vTaskDelay(pdMS_TO_TICKS(10));
    if (!atomic_load(&s_cleared)) ESP_LOGW(TAG, "the glass was not cleared within %d ms; updating anyway", WAIT_MS);
    return atomic_load(&s_cleared);
}

bool ota_screen_store_clears(const char *version, bool asked)
{
    static char cleared_for[48];   /* as panel_ota.c's version buffers */
    bool again = !strcmp(cleared_for, version);
    snprintf(cleared_for, sizeof cleared_for, "%s", version);
    return asked || !again;
}

void ota_screen_progress(int percent)
{
    atomic_store(&s_percent, percent < 0 ? 0 : percent > 100 ? 100 : percent);
    atomic_store(&s_heard_ms, now_ms());
}

void ota_screen_failed(const char *why)
{
    atomic_store(&s_why, why);
    atomic_store(&s_updating, false);
}

static void show_progress(void)
{
    int percent = atomic_load(&s_percent);
    char text[40];
    snprintf(text, sizeof text, "Updating firmware\n%d %%", panel_display_is_epd() ? percent / EPD_STEP * EPD_STEP : percent);
    lumilang_unload_notice(text);   /* the same text again redraws nothing */
}

static void clear(void)
{
    s_before = memory_now();
    s_app_was_up = plug_view_on_glass();
    ui_settings_hide();   /* deleted on the next timer pass, before the memory is measured */
    ui_settings_took_back();   /* else the app's view stays held after a failed update (SEC-32) */
    panel_gesture_enable(false);
    lumilang_unload();
    panel_display_full_next();
    s_measured = false;
}

static void measured(void)
{
    memory_t after = memory_now();
    ESP_LOGW(TAG, "cleared, local values dropped: internal %u -> %u B, largest %u -> %u B, PSRAM %u -> %u B",
             (unsigned) s_before.internal, (unsigned) after.internal, (unsigned) s_before.largest,
             (unsigned) after.largest, (unsigned) s_before.external, (unsigned) after.external);
    s_measured = true;
}

static void fail(void)
{
    const char *why = atomic_load(&s_why);
    char text[96];
    snprintf(text, sizeof text, "Update failed\n%s", why ? why : "");
    lumilang_unload_notice(text);
    s_restore_ms = now_ms() + FAILED_MS;
    s_phase = FAILED;
}

void ota_screen_receive_only(void)
{
    s_receive_only = true;
    atomic_store(&s_percent, 0);
    atomic_store(&s_heard_ms, now_ms());   /* the two minutes count from here, not from power-on */
    atomic_store(&s_updating, true);
}

/* What was up comes back: the app's view (a server document is asked for again), else the lock screen; in a boot that
 * only receives, every app, by a restart. */
static void restore(void)
{
    if (PANEL_OTA_RECEIVE && s_receive_only) panel_ota_leave_receive_only();
    lumilang_resume();
    panel_gesture_enable(true);
    if (s_app_was_up && plug_active()) plug_refresh(NULL);
    else ui_lock_show();
    s_phase = IDLE;
}

void ota_screen_service(void)
{
    if (s_phase != IDLE && !s_measured) measured();   /* a pass after clear(): the sheet's deletion has run */
    bool updating = atomic_load(&s_updating);
    if (updating && s_phase != SHOWN) {
        if (s_phase == IDLE) clear();
        s_phase = SHOWN;
        atomic_store(&s_cleared, true);
    } else if (!updating && s_phase == SHOWN) {
        fail();
    }
    if (s_phase == SHOWN) {
        show_progress();
        uint32_t heard = atomic_load(&s_heard_ms);   /* before the clock: progress landing between them is not a stall */
        if ((int32_t) (now_ms() - heard) > STALL_MS) ota_screen_failed("no progress for two minutes");
    }
    if (s_phase == FAILED && (int32_t) (now_ms() - s_restore_ms) >= 0) restore();
}
