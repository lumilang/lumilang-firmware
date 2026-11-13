/* @req UI-33
 * The FPS graph counts the display's own finished refreshes and draws them once a sample, as LVGL's monitor did, with
 * no monitor linked; off, neither the graph nor the count exists. A records image builds no chart (LV_USE_CHART 0, the
 * lumilang component): there the graph is one of the panel's own LumiLang documents, a trend fed one reading a sample by a
 * state patch (lumilang_patch_into()), never loaded again. */
#include "fps_overlay.h"

#include "lvgl.h"

/* Width shows a few seconds on the smallest board (320x240) and stays clear of the centre a sheet or pill wants. */
#define FPS_OVERLAY_W       80
#define FPS_OVERLAY_H       30
#define FPS_SAMPLE_MS       300   /* LVGL's monitor's own period, so a figure reads as it did */

static lv_obj_t *s_view;   /* the chart, or the document's holder */
static lv_timer_t *s_sampler;
static uint32_t s_refreshes, s_sampled_at;

#if LV_USE_CHART
#define FPS_OVERLAY_POINTS  30    /* one a sample: ~9 s */
#define FPS_OVERLAY_MAX_FPS 60    /* LV_DEF_REFR_PERIOD is 33 ms on this project */

static lv_chart_series_t *s_series;

static void view_create(lv_obj_t *layer)
{
    s_view = lv_chart_create(layer);
    lv_obj_remove_flag(s_view, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_view, FPS_OVERLAY_W, FPS_OVERLAY_H);
    lv_obj_align(s_view, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_set_style_pad_all(s_view, 1, 0);
    lv_obj_set_style_bg_opa(s_view, LV_OPA_50, 0);
    lv_obj_set_style_bg_color(s_view, lv_color_black(), 0);
    lv_obj_set_style_size(s_view, 0, 0, LV_PART_INDICATOR);   /* no point dots at 30 px tall */
    lv_chart_set_type(s_view, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_view, FPS_OVERLAY_POINTS);
    lv_chart_set_update_mode(s_view, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(s_view, 0, 0);
    lv_chart_set_axis_range(s_view, LV_CHART_AXIS_PRIMARY_Y, 0, FPS_OVERLAY_MAX_FPS);
    s_series = lv_chart_add_series(s_view, lv_color_white(), LV_CHART_AXIS_PRIMARY_Y);
}

static bool view_show(uint32_t fps)
{
    lv_chart_set_next_value(s_view, s_series, (int32_t) fps);
    return true;
}
#else
#include <stdio.h>

#include "esp_log.h"
#include "lumilang.h"

static const char *TAG = "fps";

/* The chart's look: 2 px border and 1 px inset, 30 samples of 0..60 fps over the inset box. */
static const char GRAPH[] =
    "{\"lumilang\":1,\"id\":\"sys_fps\","
    "\"classes\":{\"card\":{\"background-color\":\"#000000\",\"background-opacity\":50,\"border-color\":\"#e7e3e7\","
    "\"border-width\":2,\"border-radius\":\"1mm\",\"padding\":1},"
    "\"trace\":{\"stroke-color\":\"#ffffff\",\"stroke-width\":2}},"
    "\"root\":{\"type\":\"box\",\"class\":\"card\",\"width\":\"fill\",\"height\":\"fill\",\"children\":["
    "{\"type\":\"line\",\"class\":\"trace\",\"width\":\"fill\",\"height\":\"fill\","
    "\"poc-trend\":{\"value\":{\"$\":\"fps\"},\"count\":30,\"min\":0,\"max\":60}}]}}";

static void view_create(lv_obj_t *layer)
{
    s_view = lv_obj_create(layer);
    lv_obj_remove_style_all(s_view);
    lv_obj_remove_flag(s_view, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);   /* TOUCH.md rule 2 */
    lv_obj_set_size(s_view, FPS_OVERLAY_W, FPS_OVERLAY_H);
    lv_obj_align(s_view, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_set_user_data(s_view, (void *) "sys_fps");
    int bar_inset = lumilang_screen().bar_inset;
    LUMILANG_SCREEN_SET(bar_inset, 0);   /* the bar's inset would take the whole 30 px box (navbar.c render_chrome) */
    lumilang_report_t report;
    lumilang_err_t result = lumilang_load_into_local(s_view, GRAPH, "{\"fps\":0}", &report);
    LUMILANG_SCREEN_SET(bar_inset, bar_inset);
    lv_obj_set_style_bg_opa(s_view, LV_OPA_TRANSP, LV_PART_MAIN);   /* a load grounds its container opaque */
    if (result == LUMILANG_OK) return;
    ESP_LOGW(TAG, "the FPS graph was refused (%s)", lumilang_err_name(result));
    lv_obj_delete(s_view);
    s_view = NULL;
}

static bool view_show(uint32_t fps)
{
    char state[sizeof "{\"fps\":4294967295}"];
    snprintf(state, sizeof state, "{\"fps\":%u}", (unsigned) fps);
    lumilang_err_t result = lumilang_patch_into(s_view, state);
    if (result != LUMILANG_OK) ESP_LOGW(TAG, "the FPS graph refused a sample (%s); it is switched off", lumilang_err_name(result));
    return result == LUMILANG_OK;
}
#endif

static void count_refresh(lv_event_t *event)
{
    (void) event;
    s_refreshes++;
}

static void destroy(lv_display_t *display)
{
    lv_display_remove_event_cb_with_user_data(display, count_refresh, NULL);
    lv_timer_delete(s_sampler);
    lv_obj_delete(s_view);   /* a document's sheet slot goes with its holder (lumilang.c on_sheet_deleted) */
    s_sampler = NULL;
    s_view = NULL;
}

/* lv_sysmon's figure: refreshes over the time since the last sample, capped at the refresh period's rate. */
static void sample(lv_timer_t *timer)
{
    (void) timer;
    uint32_t elapsed = lv_tick_elaps(s_sampled_at);
    uint32_t fps = elapsed ? 1000 * s_refreshes / elapsed : 0;
    s_refreshes = 0;
    s_sampled_at = lv_tick_get();
    if (!view_show(LV_MIN(fps, 1000 / LV_DEF_REFR_PERIOD))) destroy(lv_display_get_default());   /* a refusal every 300 ms would flood the log */
}

static void create(lv_display_t *display)
{
    view_create(lv_display_get_layer_sys(display));
    if (!s_view) return;
    s_refreshes = 0;
    s_sampled_at = lv_tick_get();
    s_sampler = lv_timer_create(sample, FPS_SAMPLE_MS, NULL);
    lv_display_add_event_cb(display, count_refresh, LV_EVENT_REFR_READY, NULL);
}

bool fps_overlay_enabled(void) { return s_view != NULL; }

void fps_overlay_set_enabled(bool on)
{
    lv_display_t *display = lv_display_get_default();
    if (display == NULL || on == fps_overlay_enabled()) return;
    if (on) create(display);
    else destroy(display);
}
