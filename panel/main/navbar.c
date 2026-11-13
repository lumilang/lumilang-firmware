/*
 * The system navigation bar. See navbar.h for what the modes are; this file
 * is how they are drawn.
 *
 * Drawn with LumiLang, into containers on lv_layer_top(), the way ui_settings.c
 * draws the settings sheet and for the same three reasons: it survives the
 * app's screen being replaced, it is themed by the same tokens, and it lands
 * in the same tree dump uicheck reads - so the bar is graded by the rules it
 * exists to enforce, and an app target it covers is a finding rather than a
 * surprise. @req UI-6
 */
#include "navbar.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_input.h"
#include "lvgl.h"

static const char *TAG = "navbar";

static nav_mode_t s_mode = NAV_GESTURE;
static lv_obj_t *s_bar;             /* the full bar: buttons mode, or edge expanded */
static lv_obj_t *s_pill;            /* the edge pill */
static lv_obj_t *s_hint;            /* the settings-hold hint */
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

static int32_t bar_h(void)
{
    return mm_px(NAVBAR_TARGET_MM + 2 * NAVBAR_PAD_MM);
}

int navbar_inset_px(void)
{
    return s_mode == NAV_BUTTONS ? bar_h() : 0;
}

/* The placeholder documents. Tokens only, no sizes but the floor: the design
 * agent owns what these look like, and everything about their look is in
 * the styles object where it can be replaced without touching the layout.
 *
 * The bar's keys are `fill` so three share the width; the floor keeps them
 * legal on a panel too narrow to share generously. LV_SYMBOL_* are the
 * built-in FontAwesome glyphs the Montserrat faces carry; text, not icons,
 * for the same reason gen_lumilang.py gives - the fonts here have no other
 * range. */
static const char *BAR_DOC =
    "{\"lumilang\":1,\"id\":\"sys_nav\","
    "\"classes\":{\"bar\":{\"background-color\":\"surface-1\"},"
    "\"key\":{\"background-color\":\"bg\",\"color\":\"fg\",\"font\":\"title\",\"border-radius\":\"1mm\"}},"
    "\"root\":{\"type\":\"row\",\"width\":\"fill\",\"height\":\"fill\",\"class\":\"bar\","
    "\"justify\":\"space-between\",\"align\":\"center\",\"padding\":\"0.5mm\",\"gap\":\"2mm\","
    "\"children\":["
    "{\"type\":\"button\",\"id\":\"nav_back\",\"width\":\"fill\",\"height\":\"fill\",\"min-width\":\"7mm\","
    "\"min-height\":\"7mm\",\"class\":\"key\",\"text\":\"" LV_SYMBOL_LEFT "\","
    "\"on\":{\"tap\":{\"emit\":\"" NAVBAR_V_BACK "\"}}},"
    "{\"type\":\"button\",\"id\":\"nav_home\",\"width\":\"fill\",\"height\":\"fill\",\"min-width\":\"7mm\","
    "\"min-height\":\"7mm\",\"class\":\"key\",\"text\":\"" LV_SYMBOL_HOME "\","
    "\"on\":{\"tap\":{\"emit\":\"" NAVBAR_V_HOME "\"}}},"
    "{\"type\":\"button\",\"id\":\"nav_settings\",\"width\":\"fill\",\"height\":\"fill\",\"min-width\":\"7mm\","
    "\"min-height\":\"7mm\",\"class\":\"key\",\"text\":\"" LV_SYMBOL_SETTINGS "\","
    "\"on\":{\"tap\":{\"emit\":\"" NAVBAR_V_SETTINGS "\"}}}]}}";

/* The pill: one target at the floor. A tap is home because home is the one
 * destination that is always right (TOUCH.md rule 18: the exit is the
 * system's); a hold is how the other two are reached, chosen over a double
 * tap because a double tap makes the first tap wait to find out what it was,
 * and a home key that hesitates is a home key nobody trusts. */
static const char *PILL_DOC =
    "{\"lumilang\":1,\"id\":\"sys_nav_edge\","
    "\"classes\":{\"pill\":{\"background-color\":\"surface-1\",\"color\":\"muted\",\"font\":\"body\","
    "\"border-radius\":\"2mm\"}},"
    "\"root\":{\"type\":\"button\",\"id\":\"nav_edge\",\"width\":\"fill\",\"height\":\"fill\","
    "\"class\":\"pill\",\"text\":\"" LV_SYMBOL_HOME "\","
    "\"on\":{\"tap\":{\"emit\":\"" NAVBAR_V_HOME "\"},"
    "\"hold\":{\"emit\":\"" NAVBAR_V_EXPAND "\"}}}}";

static const char *HINT_DOC =
    "{\"lumilang\":1,\"id\":\"sys_hold_hint\","
    "\"classes\":{\"hint\":{\"background-color\":\"surface-1\",\"color\":\"fg\",\"font\":\"title\","
    "\"border-radius\":\"1mm\"}},"
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"class\":\"hint\","
    "\"justify\":\"center\",\"padding\":\"2mm\","
    "\"children\":[{\"type\":\"label\",\"width\":\"fill\",\"max-lines\":2,\"text-align\":\"center\","
    "\"text\":\"Keep holding for settings\"}]}}";

/* The top layer belongs to the display, and the host harness opens a display
 * per geometry; a bar pointer that outlived its display was the first thing
 * that crashed the tier-2 render with --nav. On a device the display is never
 * deleted, and this costs one event callback. */
static void on_holder_deleted(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target_obj(e);
    if (o == s_bar)  s_bar = NULL;
    if (o == s_pill) s_pill = NULL;
    if (o == s_hint) s_hint = NULL;
}

static lv_obj_t *holder(const char *name)
{
    lv_obj_t *o = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(o);
    /* Structure, not a control: the keys inside are the targets. A clickable
     * holder in front of them is the swallowing bug TOUCH.md rule 2 is about. */
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_user_data(o, (void *) name);
    lv_obj_add_event_cb(o, on_holder_deleted, LV_EVENT_DELETE, NULL);
    return o;
}

/* The renderer keeps every document above the bar by padding its container's
 * bottom by the bar's height - including a document rendered into the bar's
 * own container, which then has no height left. The first buttons render was
 * a row of three keys laid out in a container zero pixels tall. The bar is
 * the one document the inset is not for, and it says so here rather than
 * asking lumilang.c to recognise it. */
static esp_err_t render_chrome(lv_obj_t *into, const char *doc)
{
    int keep = lumilang_screen().bar_inset;
    LUMILANG_SCREEN_SET(bar_inset, 0);
    lumilang_report_t rep;
    esp_err_t err = lumilang_load_into_local(into, doc, NULL, &rep);
    LUMILANG_SCREEN_SET(bar_inset, keep);
    return err;
}

static void bar_show(void)
{
    int32_t w = lv_display_get_horizontal_resolution(NULL);
    if (!s_bar) {
        s_bar = holder("sys_nav");
    }
    lv_obj_set_size(s_bar, w, bar_h());
    lv_obj_align(s_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    if (render_chrome(s_bar, BAR_DOC) != ESP_OK) {
        ESP_LOGE(TAG, "the bar did not render");
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_bar);
    lumilang_focus_group(s_bar);
}

static void bar_hide(void)
{
    if (s_bar) lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
}

static void pill_show(void)
{
    if (!s_pill) {
        s_pill = holder("sys_nav");
    }
    lv_obj_set_size(s_pill, mm_px(NAVBAR_EDGE_W_MM), mm_px(NAVBAR_TARGET_MM));
    lv_obj_align(s_pill, LV_ALIGN_BOTTOM_MID, 0, 0);
    if (render_chrome(s_pill, PILL_DOC) != ESP_OK) {
        ESP_LOGE(TAG, "the edge pill did not render");
        lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    /* The holder is a rectangle and the pill is not; what the pill does not
     * cover shows the app underneath, not the holder's ground. */
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pill);
    lumilang_focus_group(s_pill);
}

static void pill_hide(void)
{
    if (s_pill) lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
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
        bar_hide();
        pill_show();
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
    LUMILANG_SCREEN_SET(nav, navbar_mode_name(mode));
    LUMILANG_SCREEN_SET(bar_inset, navbar_inset_px());
    switch (mode) {
    case NAV_BUTTONS: pill_hide(); bar_show(); break;
    case NAV_EDGE:    bar_hide();  pill_show(); break;
    default:          bar_hide();  pill_hide(); break;
    }
    return mode;
}

void navbar_raise(void)
{
    if (s_bar && !lv_obj_has_flag(s_bar, LV_OBJ_FLAG_HIDDEN)) lv_obj_move_foreground(s_bar);
    if (s_pill && !lv_obj_has_flag(s_pill, LV_OBJ_FLAG_HIDDEN)) lv_obj_move_foreground(s_pill);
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
        pill_hide();
        bar_show();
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
    if (!on) {
        if (s_hint) lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (!s_hint) s_hint = holder("sys_hold_hint");
    lv_obj_set_size(s_hint, lv_display_get_horizontal_resolution(NULL) * 7 / 10, mm_px(14));
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, 0);
    if (render_chrome(s_hint, HINT_DOC) != ESP_OK) {
        ESP_LOGE(TAG, "the settings hint did not render");
        lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_hint);
}
