/* @req UI-33
 * The FPS chart counts the display's own finished refreshes and charts them once a sample, as LVGL's monitor did,
 * with no monitor linked; off, neither the chart nor the count exists. A records image builds no chart (LV_USE_CHART 0,
 * the lumilang component), so there the overlay stays off until it is a LumiLang document. */
#include "fps_overlay.h"

#include "lvgl.h"

#if LV_USE_CHART

/* Width shows a few seconds on the smallest board (320x240) and stays clear of the centre a sheet or pill wants. */
#define FPS_OVERLAY_W       80
#define FPS_OVERLAY_H       30
#define FPS_OVERLAY_POINTS  30    /* one a sample: ~9 s */
#define FPS_SAMPLE_MS       300   /* LVGL's monitor's own period, so a figure reads as it did */
#define FPS_OVERLAY_MAX_FPS 60    /* LV_DEF_REFR_PERIOD is 33 ms on this project */

static lv_obj_t *s_chart;
static lv_chart_series_t *s_series;
static lv_timer_t *s_sampler;
static uint32_t s_refreshes, s_sampled_at;

static void count_refresh(lv_event_t *event)
{
    (void) event;
    s_refreshes++;
}

/* lv_sysmon's figure: refreshes over the time since the last sample, capped at the refresh period's rate. */
static void sample(lv_timer_t *timer)
{
    (void) timer;
    uint32_t elapsed = lv_tick_elaps(s_sampled_at);
    uint32_t fps = elapsed ? 1000 * s_refreshes / elapsed : 0;
    lv_chart_set_next_value(s_chart, s_series, (int32_t) LV_MIN(fps, 1000 / LV_DEF_REFR_PERIOD));
    s_refreshes = 0;
    s_sampled_at = lv_tick_get();
}

static void create(lv_display_t *display)
{
    s_chart = lv_chart_create(lv_display_get_layer_sys(display));
    lv_obj_remove_flag(s_chart, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_chart, FPS_OVERLAY_W, FPS_OVERLAY_H);
    lv_obj_align(s_chart, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_set_style_pad_all(s_chart, 1, 0);
    lv_obj_set_style_bg_opa(s_chart, LV_OPA_50, 0);
    lv_obj_set_style_bg_color(s_chart, lv_color_black(), 0);
    lv_obj_set_style_size(s_chart, 0, 0, LV_PART_INDICATOR);   /* no point dots at 30 px tall */
    lv_chart_set_type(s_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_chart, FPS_OVERLAY_POINTS);
    lv_chart_set_update_mode(s_chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(s_chart, 0, 0);
    lv_chart_set_axis_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, 0, FPS_OVERLAY_MAX_FPS);
    s_series = lv_chart_add_series(s_chart, lv_color_white(), LV_CHART_AXIS_PRIMARY_Y);
    s_refreshes = 0;
    s_sampled_at = lv_tick_get();
    s_sampler = lv_timer_create(sample, FPS_SAMPLE_MS, NULL);
    lv_display_add_event_cb(display, count_refresh, LV_EVENT_REFR_READY, NULL);
}

static void destroy(lv_display_t *display)
{
    lv_display_remove_event_cb_with_user_data(display, count_refresh, NULL);
    lv_timer_delete(s_sampler);
    lv_obj_delete(s_chart);
    s_sampler = NULL;
    s_chart = NULL;
    s_series = NULL;
}

bool fps_overlay_enabled(void) { return s_chart != NULL; }

void fps_overlay_set_enabled(bool on)
{
    lv_display_t *display = lv_display_get_default();
    if (display == NULL || on == fps_overlay_enabled()) return;
    if (on) create(display);
    else destroy(display);
}

#else
bool fps_overlay_enabled(void) { return false; }

void fps_overlay_set_enabled(bool on) { (void) on; }
#endif
