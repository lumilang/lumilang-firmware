/* The system navigation bar (navbar.h says what the modes are): one LumiLang document in the host's layer `sys_nav`,
 * its parts shown by state, themed by the same tokens and graded by the same tree dump uicheck reads. @req UI-6 */
#include "navbar.h"

#include <stdio.h>
#include <string.h>

#include "builtin_doc.h"
#include "esp_log.h"
#include "lumilang.h"
#include "lumilang_input.h"
#include "lvgl.h"

static const char *TAG = "navbar";

#define NAV_LAYER "sys_nav"

static nav_mode_t s_mode = NAV_GESTURE;
static bool s_expanded, s_hint, s_up;   /* edge: the full bar up for one choice; the settings-hold hint; the layer loaded */
static lv_timer_t *s_retract;

const char *navbar_mode_name(nav_mode_t m)
{
    switch (m) {
    case NAV_BUTTONS: return "buttons";
    case NAV_EDGE:    return "edge";
    default:          return "gesture";
    }
}

nav_mode_t navbar_mode_from(const char *name)
{
    if (name && !strcmp(name, "buttons")) return NAV_BUTTONS;
    if (name && !strcmp(name, "edge"))    return NAV_EDGE;
    if (name && strcmp(name, "gesture")) {
        ESP_LOGW(TAG, "'%s' is not a navigation mode; gesture", name);
    }
    return NAV_GESTURE;
}

nav_mode_t navbar_mode(void)
{
    return s_mode;
}

static int32_t mm_px(double mm)
{
    double px = mm * lumilang_screen().dpi / 25.4;
    int32_t down = (int32_t) px;
    return LUMILANG_PX((px - down <= 0.05) ? down : down + 1);    /* lumilang.c's rounding */
}

int navbar_inset_px(void)
{
    return s_mode == NAV_BUTTONS ? mm_px(NAVBAR_TARGET_MM + 2 * NAVBAR_PAD_MM) : 0;
}

/* @lv-obj-del NB1 holder: lv_obj_create lv_obj_remove_style_all lv_obj_remove_flag lv_obj_set_user_data lv_obj_add_event_cb -> nav_show */
/* @lv-obj-del NB1 bar_show,bar_hide: lv_obj_set_size lv_obj_align lv_obj_add_flag*2 lv_obj_remove_flag lv_obj_move_foreground -> nav_show */
/* @lv-obj-del NB1 pill_show,pill_hide: lv_obj_set_size lv_obj_align lv_obj_add_flag*2 lv_obj_remove_flag -> nav_show */
/* @lv-obj-del NB1 pill_show: lv_obj_set_style_bg_opa lv_obj_move_foreground -> nav_show */
/* @lv-obj-del NB1 navbar_raise: lv_obj_has_flag*2 lv_obj_move_foreground*2 -> nav_show */
/* The layer (screens/sys_nav.lumi.json) as the mode, the transient bar and the hint ask: closed when it shows nothing,
 * else its state patched, or built again when `build` (a mode or a display changed) or when no document of it is up. */
static void nav_show(bool build)
{
    bool bar = s_mode == NAV_BUTTONS || (s_mode == NAV_EDGE && s_expanded), pill = s_mode == NAV_EDGE && !s_expanded;
    if (!bar && !pill && !s_hint) {
        if (s_up) lumilang_layer_close(NAV_LAYER);
        s_up = false;
        return;
    }
    char state[sizeof "{\"bar\":0,\"pill\":0,\"hint\":0}"];
    snprintf(state, sizeof state, "{\"bar\":%d,\"pill\":%d,\"hint\":%d}", bar, pill, s_hint);
    if (!build && s_up && lumilang_layer_patch(NAV_LAYER, state) == LUMILANG_OK) return;
    lumilang_focus_group(NAV_LAYER);   /* before the build, which then takes focus only to give it back */
    lumilang_report_t report;
    int inset = lumilang_screen().bar_inset;
    LUMILANG_SCREEN_SET(bar_inset, 0);   /* the bar's own room is the glass; every other document stops above the bar */
    s_up = lumilang_layer_load(NAV_LAYER, builtin_document(NAV_LAYER), state, &report) == LUMILANG_OK;
    LUMILANG_SCREEN_SET(bar_inset, inset);
    if (!s_up) ESP_LOGE(TAG, "the navigation bar did not render");
}

static void retract(lv_timer_t *t)
{
    /* Called by the one-shot timer (t set; LVGL deletes a timer whose repeat
     * count has run out, so it must not be deleted here as well) or by a
     * choice on the bar (t NULL; the timer is still pending and goes now). */
    if (s_retract && !t) {
        lv_timer_delete(s_retract);
    }
    s_retract = NULL;
    if (s_mode == NAV_EDGE) {
        s_expanded = false;
        nav_show(false);
        printf("@@NAV {\"expanded\":false}\n");
        fflush(stdout);
    }
}

nav_mode_t navbar_apply(nav_mode_t mode, bool round)
{
    /* A bar across the bottom of a circle is a chord. On the 1.43" round
     * panel this project targets, a bar 7 mm up from the edge is about 17 mm
     * wide at its widest - two targets at the floor, not three - and both
     * ends of the bar are off the glass. The pill is one target on the
     * chord's centre, which fits, and the strips still carry back and
     * settings from the arc. So a round panel asking for buttons gets edge,
     * and is told. */
    if (round && mode == NAV_BUTTONS) {
        ESP_LOGW(TAG, "buttons navigation does not fit a round panel; edge");
        mode = NAV_EDGE;
    }
    if (s_retract) {
        lv_timer_delete(s_retract);
        s_retract = NULL;
    }
    s_mode = mode;
    s_expanded = false;
    LUMILANG_SCREEN_SET(nav, navbar_mode_name(mode));
    LUMILANG_SCREEN_SET(bar_inset, navbar_inset_px());
    nav_show(true);
    return mode;
}

bool navbar_event(const char *verb)
{
    if (!verb || strncmp(verb, "sys.", 4)) {
        return false;
    }
    if (!strcmp(verb, NAVBAR_V_EXPAND)) {
        if (s_mode != NAV_EDGE) {
            return true;                     /* nothing to expand into */
        }
        s_expanded = true;
        nav_show(false);
        if (s_retract) lv_timer_delete(s_retract);
        s_retract = lv_timer_create(retract, NAVBAR_EXPAND_MS, NULL);
        lv_timer_set_repeat_count(s_retract, 1);
        printf("@@NAV {\"expanded\":true}\n");
        fflush(stdout);
        return true;
    }
    /* Any other system verb is a choice: the transient bar has done its job. */
    if (s_mode == NAV_EDGE && s_retract) {
        retract(NULL);
    }
    return false;
}

void navbar_hold_hint(bool on)
{
    if (on == s_hint) return;
    s_hint = on;
    /* @lv-obj-del NB1 navbar_hold_hint.arm: lv_obj_add_flag*2 lv_obj_set_size lv_obj_align lv_obj_remove_flag lv_obj_move_foreground -> nav_show */
    nav_show(false);
}
