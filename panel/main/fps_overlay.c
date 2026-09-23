/*
 * @req UI-33
 *
 * LVGL's own lv_sysmon (LV_USE_SYSMON/LV_USE_PERF_MONITOR, on in
 * sdkconfig.defaults) is the only place this project measures a redraw:
 * lv_sysmon_show_performance() hooks LV_EVENT_REFR_START/READY,
 * RENDER_START/READY and FLUSH_START/FINISH on the display, and a periodic
 * timer turns the counts into an FPS figure it publishes on an
 * lv_subject_t - feeding its own text label. This file adds a second
 * observer to the *same* subject (lv_subject_add_observer(), the public
 * half of the same mechanism) and feeds an lv_chart with it, rather than
 * writing a second frame timer that would double the event hooks and could
 * disagree with the number lv_sysmon itself reports.
 *
 * The subject and the calculated-FPS struct are fields of lv_display_t and
 * lv_sysmon_perf_info_t, both declared only in LVGL's own `_private.h`
 * headers - there is no public getter for a calculated FPS number. LVGL
 * ships lvgl_private.h to aggregate exactly these for port/app code that
 * needs to reach past a widget's own UI, which is what this is; not a
 * workaround.
 *
 * lv_display_create() itself calls lv_sysmon_show_performance() whenever
 * LV_USE_PERF_MONITOR is on (lv_display.c) - found on a real QEMU boot,
 * not read from the header: the built-in label was on the glass, bottom
 * right, with the settings toggle at its NVS default of off. So "off"
 * cannot mean "never call show_performance()" the way the register first
 * assumed; every path here hides and pauses what LVGL already started,
 * unconditionally, the first time this runs.
 */
#include "fps_overlay.h"

#include "lvgl.h"
#include "lvgl_private.h"
#include "lv_sysmon_neutralize.h"

/* Height first: the row the owner asked for. Width is this project's own
 * choice, wide enough to show a few seconds of history on the smallest
 * board (320x240, lumilang/TOUCH.md's Bench/Small panel row) without reaching
 * the centre where a bottom sheet or the edge pill would want it. */
#define FPS_OVERLAY_W       80
#define FPS_OVERLAY_H       30
#define FPS_OVERLAY_POINTS  30   /* lv_sysmon's own 300 ms dump period: ~9 s */
#define FPS_OVERLAY_MAX_FPS 60   /* LV_DEF_REFR_PERIOD is 33 ms on this project */

static lv_obj_t *s_chart;
static lv_chart_series_t *s_series;
static bool s_neutralized;

static void fps_observer_cb(lv_observer_t *observer, lv_subject_t *subject)
{
    (void) observer;
    const lv_sysmon_perf_info_t *perf = lv_subject_get_pointer(subject);
    lv_chart_set_next_value(s_chart, s_series, (int32_t) perf->calculated.fps);
}

/* Once per boot, before this file's preference is even read: put the label
 * lv_display_create() already started back to a known, hidden, paused
 * state, so a board whose preference is off (the shipped default) never
 * shows it and never runs its periodic timer - matching what "off" claims
 * regardless of what LVGL started it in. Split from create() below so the
 * chart itself - the only part that costs more than two calls - is built
 * only the first time the preference is genuinely on. */
static void ensure_neutralized(lv_display_t *disp)
{
    if (s_neutralized) {
        return;
    }
    s_neutralized = true;
    lv_sysmon_neutralize(disp);
}

/* First genuine "on": build the chart and tap lv_sysmon's own subject.
 * Never undone - hidden rather than destroyed when turned off again. */
static void create(lv_display_t *disp)
{
    s_chart = lv_chart_create(lv_display_get_layer_sys(disp));
    lv_obj_remove_flag(s_chart, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_chart, FPS_OVERLAY_W, FPS_OVERLAY_H);
    lv_obj_align(s_chart, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_set_style_pad_all(s_chart, 1, 0);
    lv_obj_set_style_bg_opa(s_chart, LV_OPA_50, 0);
    lv_obj_set_style_bg_color(s_chart, lv_color_black(), 0);
    lv_obj_set_style_size(s_chart, 0, 0, LV_PART_INDICATOR); /* no point dots at 30px tall */

    lv_chart_set_type(s_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_chart, FPS_OVERLAY_POINTS);
    lv_chart_set_update_mode(s_chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(s_chart, 0, 0);
    lv_chart_set_axis_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, 0, FPS_OVERLAY_MAX_FPS);
    s_series = lv_chart_add_series(s_chart, lv_color_white(), LV_CHART_AXIS_PRIMARY_Y);

    /* v9.6.0 made perf_sysmon_backend.subject a heap pointer (was an
     * embedded struct field), so lv_subject_create() failing under pool
     * pressure can leave it NULL - lv_subject_add_observer() checks for that
     * internally (CONFIG_LV_USE_CHECK_ARG), so this stays a silent no-op
     * overlay rather than a crash. */
    lv_subject_add_observer(disp->perf_sysmon_backend.subject, fps_observer_cb, NULL);
}

/* No separate on/off flag to drift out of sync with the widget: the chart's
 * own hidden flag, once it exists, is the one fact that matters. */
bool fps_overlay_enabled(void)
{
    return s_chart != NULL && !lv_obj_has_flag(s_chart, LV_OBJ_FLAG_HIDDEN);
}

void fps_overlay_set_enabled(bool on)
{
    lv_display_t *disp = lv_display_get_default();
    if (disp == NULL) {
        return;
    }
    ensure_neutralized(disp);

    if (on == fps_overlay_enabled()) {
        return;
    }
    if (on) {
        if (s_chart == NULL) {
            create(disp);
        }
        lv_obj_remove_flag(s_chart, LV_OBJ_FLAG_HIDDEN);
        lv_sysmon_performance_resume(disp);
    } else {
        lv_obj_add_flag(s_chart, LV_OBJ_FLAG_HIDDEN);
        lv_sysmon_performance_pause(disp);
    }
}
