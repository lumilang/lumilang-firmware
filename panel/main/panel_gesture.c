/*
 * System gestures on the glass: the pointer, the overlay, and the runtime.
 *
 * @req UI-3
 * @req UI-4
 * @req UI-13
 * @req DEV-9
 */
#include "panel_gesture.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "lumilang.h"
#include "gesture.h"
#include "panel.h"
#include "plug.h"

static const char *TAG = "gesture";

static gest_t          s_g;
static lv_indev_t     *s_indev;
static lv_indev_read_cb_t s_inner;         /* the board's own read callback */
static bool            s_on = true;
static bool            s_started;

/* The display timeout, and the rule that the touch which ends it is consumed.
 * @req UI-13
 *
 * `s_applied` is what the panel was last *told* to do, kept apart from
 * wake_state() because the two legitimately disagree for part of a frame: a
 * touch clears the state to active inside the read callback, and the service
 * pass below is what has to notice that and put the light back on. Comparing
 * against the state rather than against what was applied would miss exactly
 * that transition - the one a person is standing there waiting for. */
static wake_t          s_w;
static panel_present_t s_applied = PANEL_PRESENT_ACTIVE;
static bool            s_darkens;

/* A board with no backlight has no code to drive one: panel_display.c is left
 * out of an image built for the emulated panel, so this symbol is simply
 * absent there. Weak, and checked before it is called, which is the same
 * shape main.c uses for a capability a set did not ask for. */
__attribute__((weak)) void panel_display_backlight(bool on);

/* What the read callback leaves for the service pass. `volatile` because the
 * two run at different points in the same loop and the compiler has no way to
 * know the callback is called from inside lv_timer_handler(). */
static volatile gest_action_t s_pending;
static volatile bool          s_claimed;   /* a stroke was taken this frame */

/* The double-back escape. An app may consume `sys.back`, but not twice: a
 * second back gesture inside this window goes to the runtime whatever the app
 * says, so an app that consumes back in a loop cannot trap anybody. */
#define BACK_REPEAT_MS 1500
static uint32_t s_last_back_ms;
static bool     s_last_back_eaten;

/* How long "already home" stays up. */
#define SAID_MS 1200
static uint32_t s_said_until;

static lv_obj_t *s_overlay;      /* the chevron / bar, on the top layer */
static lv_obj_t *s_said;         /* the "already home" pill */

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static int32_t mm(double v)
{
    return (int32_t) ((v * lumilang_dpi() / 25.4) + 0.5);
}

/* ------------------------------------------------------------- exclusion --- */

/* Does the point land inside a node that claimed its rect back?
 *
 * lumilang.c marks such a node with LV_OBJ_FLAG_USER_1 and nothing else in this
 * application uses that flag. Walking the live tree at press time, rather than
 * keeping a registry of rectangles, means there is no lifetime to get wrong:
 * a widget that has been deleted is not in the tree to be found, which is the
 * failure mode a registry of lv_obj_t* would have had the first time a screen
 * was replaced mid-gesture.
 *
 * The walk is bounded by the widget count, which CAP-1 already bounds, and it
 * happens once per press rather than once per sample. */
static bool excluded_at(lv_obj_t *obj, int32_t x, int32_t y)
{
    if (!obj) {
        return false;
    }
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    if (x < a.x1 || x > a.x2 || y < a.y1 || y > a.y2) {
        return false;                      /* nothing below it can contain the point */
    }
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_USER_1)) {
        return true;
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < n; i++) {
        if (excluded_at(lv_obj_get_child(obj, i), x, y)) {
            return true;
        }
    }
    return false;
}

/* --------------------------------------------------- the bottom strip ----- */

/* Hold every scrolling view still for the length of one stroke. @req UI-5
 *
 * Both layers, and the second one is not belt and braces: the settings sheet
 * and the navigation bar are on lv_layer_top() (panel_gesture.h says why),
 * and the sheet is the only scrolling view this application has. A walk that
 * covered the active screen alone therefore pinned nothing that could move,
 * and the rule this function exists to enforce - that a stroke starting in
 * the bottom strip belongs to the gesture layer and not to the scroll layer -
 * was true only because nothing scrolled. It was found by writing the
 * precedence down (lumilang/TOUCH.md) and then testing each boundary.
 *
 * gesture.c decides *whether* (gest_scroll_allowed); this is the whole of
 * *how*. LVGL picks the object a stroke will scroll on the first sample that
 * exceeds the drag threshold, by walking up from the widget under the finger
 * looking for LV_OBJ_FLAG_SCROLLABLE. Taking the flag off before that walk
 * happens means the walk finds nothing and the stroke is not a scroll - and
 * nothing else changes: the flag has no bearing on hit testing, so the press
 * still reaches the widget under it and still becomes a click on release.
 * That is exactly the rule's "a press that does not move is still an ordinary
 * tap", with no deferral and no second recogniser to wait for.
 *
 * Which objects were pinned is recorded on the objects, in LV_OBJ_FLAG_USER_2,
 * rather than in a table of lv_obj_t* here. The reason is the one excluded_at()
 * gives above: a screen can be replaced mid-stroke, and the first thing a table
 * of pointers would hold afterwards is a widget that has been deleted. A flag
 * is true for exactly as long as the object is, and an object that went away
 * took its flag with it.
 */
static void pin_scrollables(lv_obj_t *obj)
{
    if (!obj) {
        return;
    }
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE)) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(obj, LV_OBJ_FLAG_USER_2);
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < n; i++) {
        pin_scrollables(lv_obj_get_child(obj, i));
    }
}

static void unpin_scrollables(lv_obj_t *obj)
{
    if (!obj) {
        return;
    }
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_USER_2)) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_USER_2);
        lv_obj_add_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < n; i++) {
        unpin_scrollables(lv_obj_get_child(obj, i));
    }
}

/* ----------------------------------------------------------- the pointer --- */

static void read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    /* The board's own reader first: this wraps it, it does not replace it. */
    if (s_inner) {
        s_inner(indev, data);
    }

    bool pressed = (data->state == LV_INDEV_STATE_PRESSED);
    uint32_t t = data->timestamp ? data->timestamp : now_ms();

    /* The display timeout, first of everything and above the recogniser.
     * @req UI-13
     *
     * Before the `s_on` check below, and that is not an ordering accident: the
     * escapes are switched off while a screen the core owns is coming up, and
     * a panel asleep behind one of those still must not be pressed by the
     * touch that wakes it. Waking is not a gesture; it is what happens to
     * every touch before anything decides what kind of touch it was.
     *
     * The sample is rewritten rather than dropped by returning early. LVGL is
     * about to route whatever `data` holds, so a swallowed press has to leave
     * here as a release - return early with the press still in the struct and
     * the widget under the finger gets it, which is the bug this exists to
     * prevent. Nothing below runs either, so gest_feed() never sees the
     * stroke and no detector is left holding half of one. */
    if (!wake_input(&s_w, pressed, t)) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (!s_on) {
        return;
    }

    int32_t x = data->point.x, y = data->point.y;

    /* The exclusion question is only worth asking on the press sample, and
     * only when the press is actually in a strip - otherwise this would walk
     * the widget tree on every pointer read for no reason. */
    bool excl = false;
    bool press_edge = pressed && !s_g.down;
    if (press_edge && gest_edge_at(&s_g, x, y) != GEST_EDGE_NONE) {
        excl = excluded_at(lv_screen_active(), x, y);
    }

    /* The bottom strip is not shared with the scroll recogniser. Decided on
     * the press sample, before LVGL has been offered the point, which is the
     * whole reason this wrapper exists - by the time a widget could answer,
     * the 2 mm scroll threshold has already been crossed. @req UI-5 */
    if (press_edge && !gest_scroll_allowed(&s_g, x, y)) {
        pin_scrollables(lv_screen_active());
        pin_scrollables(lv_layer_top());
    } else if (!pressed && s_g.down) {
        unpin_scrollables(lv_screen_active());
        unpin_scrollables(lv_layer_top());
    }

    gest_phase_t before = s_g.phase;
    gest_phase_t phase  = gest_feed(&s_g, x, y, pressed, t, excl);

    if (phase == GEST_PHASE_DRAG && before != GEST_PHASE_DRAG) {
        /* The moment the stroke changes hands. LVGL's own primitive for it:
         * the widget under the finger gets PRESS_LOST instead of a click, and
         * every further PRESSED sample is dropped until the finger lifts. */
        lv_indev_wait_release(indev);
        s_claimed = true;
    }
    if (phase == GEST_PHASE_COMMIT) {
        s_pending = gest_action(&s_g);
    }
}

void panel_gesture_start(lv_indev_t *indev, int w, int h, int dpi, bool round)
{
    gest_panel_t p = { .w = w, .h = h, .dpi = dpi, .round = round };
    gest_init(&s_g, &p);

    s_indev = indev;
    if (indev) {
        s_inner = lv_indev_get_read_cb(indev);
        lv_indev_set_read_cb(indev, read_cb);
    }
    s_started = true;

    /* Machine-readable, because the harness has to be able to assert that an
     * image has gestures and what size its strips are - and because a person
     * reading a boot log should be able to see that something is watching the
     * pointer. A privilege nobody can see is a privilege nobody audits. */
    printf("@@GEST {\"strip\":%d,\"claim\":%d,\"commit\":%d,\"cancel\":%d,"
           "\"dpi\":%d,\"round\":%s}\n",
           (int) s_g.strip_px, (int) s_g.claim_px, (int) s_g.commit_px,
           (int) s_g.cancel_px, dpi, round ? "true" : "false");
    fflush(stdout);
}

void panel_gesture_enable(bool on)
{
    s_on = on;
    if (!on) {
        /* Drop any stroke in flight rather than leaving the state machine
         * half-way through one that will never be released. */
        gest_feed(&s_g, 0, 0, false, now_ms(), false);
        s_pending = GEST_NONE;
        /* And give back anything the bottom strip was holding still. A stroke
         * abandoned here never sees its release sample, and a list that stayed
         * pinned would read as a list that had stopped working. @req UI-5 */
        unpin_scrollables(lv_screen_active());
        unpin_scrollables(lv_layer_top());
    }
}

int panel_gesture_inset(void)
{
    return s_started ? (int) s_g.strip_px : 0;
}

/* ------------------------------------------------------------- the overlay - */

static void overlay_hide(void)
{
    if (s_overlay) {
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

static void overlay_draw(void)
{
    if (!s_overlay) {
        s_overlay = lv_obj_create(lv_layer_top());
        /* Not clickable, and not scrollable. An overlay that takes a tap is
         * precisely the swallowing bug lumilang.c had to fix in every layout
         * container: the press reaches the thing underneath, it highlights,
         * and nothing happens. TOUCH.md rule 2. */
        lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_border_width(s_overlay, 0, 0);
        lv_obj_set_style_pad_all(s_overlay, 0, 0);
        lv_obj_set_user_data(s_overlay, (void *) "sys_gesture");
        lv_obj_t *l = lv_label_create(s_overlay);
        lv_obj_center(l);
        lv_obj_set_style_text_color(l, lumilang_token("bg"), 0);
    }
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_overlay);

    int p = gest_progress(&s_g);
    bool go = gest_will_commit(&s_g);
    /* LumiLang's own tokens, so the overlay follows whatever the theme is rather
     * than carrying a second palette that drifts from it. */
    lv_obj_set_style_bg_color(s_overlay, lumilang_token(go ? "fg" : "accent"), 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_COVER, 0);

    lv_obj_t *l = lv_obj_get_child(s_overlay, 0);
    lv_obj_set_style_text_color(l, lumilang_token("bg"), 0);

    switch (s_g.edge) {
    case GEST_EDGE_LEFT:
    case GEST_EDGE_RIGHT: {
        /* A chevron on a rounded tab that grows out of the edge as the finger
         * travels, and turns from accent to fg when letting go would act. */
        int32_t w = mm(3) + mm(5) * p / 1000;
        int32_t h = mm(14);
        lv_obj_set_size(s_overlay, w, h);
        lv_obj_set_style_radius(s_overlay, h / 2, 0);
        bool left = (s_g.edge == GEST_EDGE_LEFT);
        lv_obj_align(s_overlay, left ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, 0, 0);
        lv_label_set_text(l, left ? LV_SYMBOL_LEFT : LV_SYMBOL_RIGHT);
        break;
    }
    default: {
        /* A short bar for home and settings: the same vocabulary, on the axis
         * the gesture is actually travelling. */
        int32_t w = mm(24);
        int32_t h = mm(2) + mm(6) * p / 1000;
        lv_obj_set_size(s_overlay, w, h);
        lv_obj_set_style_radius(s_overlay, mm(1), 0);
        bool top = (s_g.edge == GEST_EDGE_TOP);
        lv_obj_align(s_overlay, top ? LV_ALIGN_TOP_MID : LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_label_set_text(l, top ? LV_SYMBOL_DOWN : LV_SYMBOL_UP);
        break;
    }
    }
}

/* DEV-9: a gesture that silently does nothing is the failure to avoid. Back
 * from the home screen with an empty stack has nowhere to go, and saying so is
 * the whole of the answer - a person who gets no response concludes the panel
 * missed the gesture and does it again, harder. */
static void say(const char *text)
{
    if (!s_said) {
        s_said = lv_obj_create(lv_layer_top());
        lv_obj_remove_flag(s_said, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(s_said, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_border_width(s_said, 0, 0);
        lv_obj_set_style_pad_all(s_said, mm(2), 0);
        lv_obj_set_size(s_said, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(s_said, lumilang_token("surface"), 0);
        lv_obj_set_style_bg_opa(s_said, LV_OPA_90, 0);
        lv_obj_set_user_data(s_said, (void *) "sys_said");
        lv_obj_t *l = lv_label_create(s_said);
        lv_obj_center(l);
        lv_obj_set_style_text_color(l, lumilang_token("fg"), 0);
    }
    lv_label_set_text(lv_obj_get_child(s_said, 0), text);
    lv_obj_set_style_radius(s_said, mm(2), 0);
    /* Above the bottom edge rather than under the finger - TOUCH.md rule 4
     * says feedback under the point of contact is invisible by construction. */
    lv_obj_align(s_said, LV_ALIGN_CENTER, 0, 0);
    lv_obj_remove_flag(s_said, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_said);
    s_said_until = now_ms() + SAID_MS;
}

/* ------------------------------------------------------------------- act --- */

/* What is on the glass, in front of whatever the plugin runtime thinks. The
 * settings sheet and the provisioning screen are the panel's own, and back has
 * to unwind them before it starts navigating a set the person cannot even see.
 * Returns true if it dealt with the gesture itself. */
static bool core_screen_back(void)
{
    if (ui_settings_visible()) {
        ui_settings_hide();
        return true;
    }
    if (ui_settings_handed_off()) {
        /* Provisioning took the whole screen. Going home puts the set back on
         * it, which is the only sensible reading of "back" from here. */
        ui_settings_took_back();
        plug_home();
        return true;
    }
    return false;
}

static void do_back(void)
{
    if (core_screen_back()) {
        return;
    }
    uint32_t t = now_ms();
    /* The escape that makes the guarantee real. If the last back was consumed
     * by the app and this one is inside the window, the runtime takes it
     * whatever the app would say. */
    bool force = s_last_back_eaten && (t - s_last_back_ms) < BACK_REPEAT_MS;

    plug_back_t r = plug_back(force);
    s_last_back_ms = t;
    s_last_back_eaten = (r == PLUG_BACK_APP);

    switch (r) {
    case PLUG_BACK_APP:     break;             /* the app changed something */
    case PLUG_BACK_POPPED:  break;
    case PLUG_BACK_HOME:    break;
    case PLUG_BACK_NOWHERE: say("already home"); break;
    }
}

/* The navigation bar's keys arrive here as verbs and leave as the same
 * pending action a gesture would have left, so buttons and strips are one
 * path with one set of rules - the double-back escape, "already home", the
 * settings sheet unwinding first - rather than two that drift. Deferred to
 * the service pass for the same reason gestures are: the emit is delivered
 * from inside an LVGL click event, and replacing the screen under a widget
 * that is still handling its own click is not a thing to do. */
bool panel_gesture_verb(const char *verb)
{
    if (!verb) {
        return false;
    }
    if (!strcmp(verb, "sys.back"))          s_pending = GEST_BACK;
    else if (!strcmp(verb, "sys.home"))     s_pending = GEST_HOME;
    else if (!strcmp(verb, "sys.settings")) s_pending = GEST_SETTINGS;
    else return false;
    return true;
}

/* ------------------------------------------------------- the display timeout */

void panel_idle_start(uint32_t dim_ms, uint32_t off_ms, bool darkens)
{
    s_darkens = darkens;
    s_applied = PANEL_PRESENT_ACTIVE;
    wake_init(&s_w, dim_ms, off_ms, now_ms());
    printf("@@PRESENT {\"state\":\"active\",\"dim_ms\":%u,\"off_ms\":%u,"
           "\"off\":\"%s\"}\n", (unsigned) dim_ms, (unsigned) off_ms,
           darkens ? "dark" : "held");
    fflush(stdout);
}

panel_present_t panel_present(void)
{
    return wake_state(&s_w);
}

bool panel_updating(void)
{
    return wake_state(&s_w) != PANEL_PRESENT_OFF;
}

/* What a state costs this panel, which is a property of the panel and not a
 * constant. @req UI-13
 *
 * On a backlit LCD "off" is the light going out. On a reflective panel the
 * image is still there without power, so off is *stop updating* and nothing
 * else - and a timeout implemented as "turn the backlight off" would do
 * nothing at all on one while looking perfectly correct in code. So both are
 * done, each guarded by what the board actually has: the refresh timer is
 * paused on every panel, and the light is switched only on a panel that has
 * one to switch. panel_darkens() is where that answer comes from, and where
 * #41's `emission` axis lands when it exists.
 *
 * Dim is a state and not yet a level, and that is stated rather than hidden:
 * setting a level needs a board that can say whether it dims at all, which is
 * #50's brightness half and is not built. What dim does today is be reported,
 * be reached on the clock, and be cleared by a touch that still counts as a
 * touch - the panel is legible, so a person aiming at something is aiming at
 * it. The moment a board can answer, the level is set here and nothing else
 * moves. */
static void present_apply(panel_present_t p)
{
    lv_display_t *d = lv_display_get_default();
    lv_timer_t *refr = d ? lv_display_get_refr_timer(d) : NULL;

    if (p == PANEL_PRESENT_OFF) {
        if (refr) {
            lv_timer_pause(refr);
        }
        if (s_darkens && panel_display_backlight) {
            panel_display_backlight(false);
        }
        /* And whatever the recogniser was half-way through is dropped rather
         * than left waiting for a release that is now going to be eaten. Same
         * argument as panel_gesture_enable(false) makes. */
        gest_feed(&s_g, 0, 0, false, now_ms(), false);
        s_pending = GEST_NONE;
    } else {
        /* Drawing first and light second, so what comes up is a frame this
         * panel drew rather than the one it stopped on. */
        if (refr) {
            lv_timer_resume(refr);
        }
        if (lv_screen_active()) {
            lv_obj_invalidate(lv_screen_active());
        }
        if (s_darkens && panel_display_backlight) {
            panel_display_backlight(true);
        }
    }

    /* Machine-readable for the same reason @@GEST is: a panel that has decided
     * to stop showing anything should say so where a person reading a boot log
     * and a harness reading a stream can both see it. */
    printf("@@PRESENT {\"state\":\"%s\",\"off\":\"%s\"}\n",
           wake_present_name(p), s_darkens ? "dark" : "held");
    fflush(stdout);
    ESP_LOGI(TAG, "panel is %s", wake_present_name(p));
}

void panel_gesture_service(void)
{
    if (!s_started) {
        return;
    }

    /* The timeout, before anything is drawn or acted on. @req UI-13 */
    panel_present_t now = wake_tick(&s_w, now_ms());
    if (now != s_applied) {
        s_applied = now;
        present_apply(now);
    }

    if (s_said_until && now_ms() >= s_said_until) {
        s_said_until = 0;
        if (s_said) {
            lv_obj_add_flag(s_said, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (s_g.phase == GEST_PHASE_DRAG) {
        overlay_draw();
    } else {
        overlay_hide();
    }

    gest_action_t a = s_pending;
    if (a == GEST_NONE) {
        return;
    }
    s_pending = GEST_NONE;

    switch (a) {
    case GEST_BACK:
        do_back();
        break;
    case GEST_HOME:
        /* Home is a destination, so it clears everything in front of the set
         * on its way there rather than unwinding one layer at a time. */
        if (ui_settings_visible() || ui_settings_handed_off()) {
            ui_settings_hide();
            ui_settings_took_back();
            plug_home();
        } else if (plug_at_home()) {
            say("already home");
        } else {
            plug_home();
        }
        break;
    case GEST_SETTINGS:
        ui_settings_show();
        break;
    default:
        break;
    }
    ESP_LOGD(TAG, "gesture %d acted", (int) a);
}
