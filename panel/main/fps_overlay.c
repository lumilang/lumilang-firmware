/* @req UI-33
 * The FPS graph says whether frames were late, with no monitor linked: finished refreshes over the time a refresh was
 * due, full rate when none was due (idle, drawn muted); off, neither the graph nor the count exists. The graph is the
 * document in the layer sys_fps (screens/sys_fps.lumi.json: 80x30 px, 2 px in from the top right corner), a trend fed
 * one reading a sample by a state patch, never loaded again. */
#include "fps_overlay.h"

#include <stdio.h>

#include "builtin_doc.h"
#include "esp_log.h"
#include "lumilang.h"
#include "lvgl.h"

#define FPS_SAMPLE_MS 300   /* LVGL's monitor's own period, so a figure reads as it did */

static const char *TAG = "fps";

#define FPS_FULL (1000 / LV_DEF_REFR_PERIOD)

static lv_timer_t *s_sampler;
static uint32_t s_refreshes, s_due_ms, s_due_since;
static bool s_due, s_patching, s_own;

/* LumiLang and LVGL both announce each invalidated area here; the first after a refresh starts the due clock. A full-frame
 * display (e-paper) announces none and reads idle. */
static void note_due(lv_event_t *event)
{
    (void) event;
    if (s_patching) s_own = true;   /* the graph's own repaint, the next frame to finish, is not a frame anything waited for */
    if (s_due || s_own) return;
    s_due = true;
    s_due_since = lv_tick_get();
}

static void count_refresh(lv_event_t *event)
{
    (void) event;
    if (s_due) {
        s_refreshes++;
        s_due_ms += lv_tick_elaps(s_due_since);
        s_due = false;
    }
    s_own = false;
}

static void destroy(lv_display_t *display)
{
    lv_display_remove_event_cb_with_user_data(display, count_refresh, NULL);
    lv_display_remove_event_cb_with_user_data(display, note_due, NULL);
    lv_timer_delete(s_sampler);
    s_sampler = NULL;
    lumilang_layer_close("sys_fps");
}

/* Finished refreshes over the time one was due, never above the full rate; nothing due all sample reads full and idle. */
static void sample(lv_timer_t *timer)
{
    (void) timer;
    if (s_due) {
        s_due_ms += lv_tick_elaps(s_due_since);   /* a frame still unfinished counts now, not when it ends */
        s_due_since = lv_tick_get();
    }
    bool idle = s_refreshes == 0 && s_due_ms == 0;
    uint32_t fps = s_due_ms ? 1000 * s_refreshes / s_due_ms : FPS_FULL;
    s_refreshes = s_due_ms = 0;
    char state[sizeof "{\"fps\":4294967295,\"idle\":1}"];
    snprintf(state, sizeof state, "{\"fps\":%u,\"idle\":%d}", (unsigned) LV_MIN(fps, FPS_FULL), idle);
    s_patching = true;
    lumilang_err_t result = lumilang_layer_patch("sys_fps", state);
    s_patching = false;
    if (result == LUMILANG_OK) return;
    ESP_LOGW(TAG, "the FPS graph refused a sample (%s); it is switched off", lumilang_err_name(result));
    destroy(lv_display_get_default());   /* a refusal every 300 ms would flood the log */
}

static void create(lv_display_t *display)
{
    lumilang_report_t report;
    lumilang_err_t result = lumilang_layer_load("sys_fps", builtin_document("sys_fps"), "{\"fps\":30,\"idle\":1}", &report);
    if (result != LUMILANG_OK) {
        ESP_LOGW(TAG, "the FPS graph was refused (%s)", lumilang_err_name(result));
        return;
    }
    s_refreshes = s_due_ms = 0;
    s_due = s_own = false;
    s_sampler = lv_timer_create(sample, FPS_SAMPLE_MS, NULL);
    lv_display_add_event_cb(display, note_due, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(display, count_refresh, LV_EVENT_REFR_READY, NULL);
}

bool fps_overlay_enabled(void) { return s_sampler != NULL; }

void fps_overlay_set_enabled(bool on)
{
    lv_display_t *display = lv_display_get_default();
    if (display == NULL || on == fps_overlay_enabled()) return;
    if (on) create(display);
    else destroy(display);
}
