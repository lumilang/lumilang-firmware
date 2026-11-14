/* @req UI-33
 * The FPS graph counts the display's own finished refreshes and draws them once a sample, as LVGL's monitor did, with
 * no monitor linked; off, neither the graph nor the count exists. The graph is the document in the layer sys_fps, a
 * trend fed one reading a sample by a state patch, never loaded again. */
#include "fps_overlay.h"

#include <stdio.h>

#include "esp_log.h"
#include "lumilang.h"
#include "lvgl.h"

#define FPS_SAMPLE_MS 300   /* LVGL's monitor's own period, so a figure reads as it did */

static const char *TAG = "fps";

/* 80x30 px in the top right corner, 2 px in: a few seconds on the smallest board (320x240), clear of the centre a sheet
 * or pill wants; 30 samples of 0..60 fps (LV_DEF_REFR_PERIOD is 33 ms) over the inset box. */
static const char GRAPH[] =
    "{\"lumilang\":1,\"id\":\"sys_fps\","
    "\"classes\":{\"card\":{\"background-color\":\"bg\",\"background-opacity\":50,\"border-color\":\"fg\","
    "\"border-width\":2,\"border-radius\":\"1mm\",\"padding\":1},"
    "\"trace\":{\"stroke-color\":\"fg\",\"stroke-width\":2}},"
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":2,\"align\":\"end\",\"children\":["
    "{\"type\":\"box\",\"class\":\"card\",\"width\":80,\"height\":30,\"children\":["
    "{\"type\":\"line\",\"id\":\"sys_fps_trend\",\"class\":\"trace\",\"width\":\"fill\",\"height\":\"fill\","
    "\"poc-trend\":{\"value\":\"{fps}\",\"count\":30,\"min\":0,\"max\":60}}]}]}}";

static lv_timer_t *s_sampler;
static uint32_t s_refreshes, s_sampled_at;

static void count_refresh(lv_event_t *event)
{
    (void) event;
    s_refreshes++;
}

static void destroy(lv_display_t *display)
{
    lv_display_remove_event_cb_with_user_data(display, count_refresh, NULL);
    lv_timer_delete(s_sampler);
    s_sampler = NULL;
    lumilang_layer_close("sys_fps");
}

/* lv_sysmon's figure: refreshes over the time since the last sample, capped at the refresh period's rate. */
static void sample(lv_timer_t *timer)
{
    (void) timer;
    uint32_t elapsed = lv_tick_elaps(s_sampled_at);
    uint32_t fps = elapsed ? 1000 * s_refreshes / elapsed : 0;
    s_refreshes = 0;
    s_sampled_at = lv_tick_get();
    char state[sizeof "{\"fps\":4294967295}"];
    snprintf(state, sizeof state, "{\"fps\":%u}", (unsigned) LV_MIN(fps, 1000 / LV_DEF_REFR_PERIOD));
    lumilang_err_t result = lumilang_layer_patch("sys_fps", state);
    if (result == LUMILANG_OK) return;
    ESP_LOGW(TAG, "the FPS graph refused a sample (%s); it is switched off", lumilang_err_name(result));
    destroy(lv_display_get_default());   /* a refusal every 300 ms would flood the log */
}

static void create(lv_display_t *display)
{
    lumilang_report_t report;
    lumilang_err_t result = lumilang_layer_load("sys_fps", GRAPH, "{\"fps\":0}", &report);
    if (result != LUMILANG_OK) {
        ESP_LOGW(TAG, "the FPS graph was refused (%s)", lumilang_err_name(result));
        return;
    }
    s_refreshes = 0;
    s_sampled_at = lv_tick_get();
    s_sampler = lv_timer_create(sample, FPS_SAMPLE_MS, NULL);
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
