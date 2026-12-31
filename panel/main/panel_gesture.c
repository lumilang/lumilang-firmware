/*
 * System gestures on the glass: the pointer, the overlay, and the runtime.
 *
 * @req UI-3
 * @req UI-4
 * @req UI-13
 * @req DEV-9
 */
#include "panel_gesture.h"
#include "panel_theme.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "builtin_doc.h"
#include "display_options.h"
#include "display_test.h"
#include "lumilang.h"
#include "lumilang_colors.h"
#include "lumilang_input.h"
#include "gesture.h"
#include "panel.h"
#include "panel_backlight.h"
#include "plug.h"
#include "sdkconfig.h"
#if CONFIG_PANEL_SENSOR_PRESENCE && !PANEL_SIM
#include "presence.h"
#endif

static const char *TAG = "gesture";

static gest_t          s_g;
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
__attribute__((weak)) void panel_display_light(bool lit);

/* What the read callback leaves for the service pass. `volatile` because the
 * two run at different points in the same loop and the compiler has no way to
 * know the callback is called from inside lv_timer_handler(). */
static volatile gest_action_t s_pending;
/* The same commit as a document swipe; NULL for a bar key. @req UI-53 */
static const char *volatile s_pending_swipe;
static volatile bool          s_claimed;   /* a stroke was taken this frame */
/* The page drag (UI-98): its recogniser, and the document swipe a commit left
 * for the service pass (deferred for the reason an edge stroke's is). */
static gest_pan_t s_pan;
static const char *volatile s_pan_swipe;

/* The double-back escape. An app may consume `sys.back`, but not twice: a
 * second back gesture inside this window goes to the runtime whatever the app
 * says, so an app that consumes back in a loop cannot trap anybody. */
#define BACK_REPEAT_MS 1500
static uint32_t s_last_back_ms;
static bool     s_last_back_eaten;

/* How long "already home" stays up. */
#define SAID_MS 1200
static uint32_t s_said_until;

/* The handle's way out, the `handle` class's 180 ms (screens/sys_gesture.lumi.json): then it is hidden, as the objects
 * hid theirs at their fade's end, and no reader grades a handle nobody sees. @req UI-11 */
#define GONE_MS 180
static uint32_t s_gone_until;

/* The escapes switched off and the panel gone dark mid-stroke take the handle off at once, above its definition. */
static void handle_kill(void);
static void press_ends_wait(void);

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static int32_t mm(double v)
{
    /* @req DEV-19: the pointer is in device pixels, lumilang_screen().dpi is the document's. */
    const int dpi = LUMILANG_PX(lumilang_screen().dpi);
    return (int32_t) ((v * dpi / 25.4) + 0.5);
}

/* ------------------------------------------------------------- exclusion --- */

/* Whom a press there leaves the drag to: an edge strip, a screen that turns no pages, a control or a scroller. */
static bool pan_owned(int32_t x, int32_t y)
{
    return gest_edge_at(&s_g, x, y) != GEST_EDGE_NONE || !lumilang_swipe_verb("left") || !lumilang_swipe_verb("right") ||
           lumilang_claims_at(x, y);
}

/* The page drag, one sample: the screen follows the finger while it is
 * claimed, and a commit leaves the document's own swipe pending, as an edge
 * stroke's does. A screen that does not turn pages never starts one. @req UI-98 */
static void pan_feed(int32_t x, int32_t y, bool pressed, uint32_t t, bool press_edge)
{
    if (s_g.phase == GEST_PHASE_DRAG) {
        return;                                 /* an edge stroke has it */
    }
    bool owned = press_edge && pan_owned(x, y);
    if (!press_edge && s_pan.phase != GEST_PHASE_WATCH && s_pan.phase != GEST_PHASE_DRAG && pressed) {
        return;
    }
    gest_phase_t before = s_pan.phase;
    gest_phase_t phase  = gest_pan_feed(&s_pan, x, y, pressed, t, owned);
    if (phase == GEST_PHASE_DRAG) {
        if (before != GEST_PHASE_DRAG && s_g.phase != GEST_PHASE_DRAG) {
            lumilang_input_cancel();               /* the document's press is lost, never a click */
            s_claimed = true;
        }
        lumilang_screen_shift(s_pan.dx);
    } else if (before == GEST_PHASE_DRAG) {
        lumilang_screen_shift(0);
        if (gest_pan_step(&s_pan)) {
            s_pan_swipe = gest_pan_step(&s_pan) > 0 ? "left" : "right";
        }
    }
}

/* ----------------------------------------------------------- the pointer --- */

/* @req UI-101: a finger is the pointer, and the ring belongs to the keys. */
static void touch_hides_ring(bool pressed)
{
    if (pressed) lumilang_focus_ring(false);
}

static void read_cb(lumilang_sample_t *sample)
{
    bool pressed = sample->down;
    touch_hides_ring(pressed);
    uint32_t t = sample->ms ? sample->ms : now_ms();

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
        sample->down = false;
        return;
    }

    if (!s_on) {
        return;
    }

    int32_t x = sample->x, y = sample->y;

    /* Asked on the press sample in a strip alone: the records' walk is per press, not per pointer read. */
    bool excl = false;
    bool press_edge = pressed && !s_g.down;
    if (press_edge) press_ends_wait();
    if (press_edge && gest_edge_at(&s_g, x, y) != GEST_EDGE_NONE) {
        /* @lv-obj-del TA1 claims_back,excluded_at: lv_obj_has_flag lv_obj_hit_test -> lumilang_claims_at */
        excl = lumilang_claims_at(x, y) & LUMILANG_CLAIM_STRIP;   /* @req UI-4: a drag or `touch-action: none` claimed it back */
    }

    /* The bottom strip is not shared with the scroll recogniser. Decided on
     * the press sample, before LVGL has been offered the point, which is the
     * whole reason this wrapper exists - by the time a widget could answer,
     * the 2 mm scroll threshold has already been crossed. @req UI-5 */
    if (press_edge && !gest_scroll_allowed(&s_g, x, y)) {
        lumilang_scroll_hold(true);
    } else if (!pressed && s_g.down) {
        lumilang_scroll_hold(false);
    }

    gest_phase_t before = s_g.phase;
    gest_phase_t phase  = gest_feed(&s_g, x, y, pressed, t, excl);
    pan_feed(x, y, pressed, t, press_edge);

    if (phase == GEST_PHASE_DRAG && before != GEST_PHASE_DRAG) {
        /* The moment the stroke changes hands. LVGL's own primitive for it:
         * the widget under the finger gets PRESS_LOST instead of a click, and
         * every further PRESSED sample is dropped until the finger lifts. */
        lumilang_input_cancel();
        s_claimed = true;
    }
    if (phase == GEST_PHASE_COMMIT) {
        s_pending = gest_action(&s_g);
        s_pending_swipe = gest_swipe_dir(&s_g);
    }
}

/* The stroke in flight and anything it left pending, forgotten. */
static void drop_stroke(void)
{
    gest_feed(&s_g, 0, 0, false, now_ms(), false);
    if (s_pan.phase == GEST_PHASE_DRAG) {
        lumilang_screen_shift(0);
    }
    gest_pan_feed(&s_pan, 0, 0, false, now_ms(), false);
    s_pan_swipe = NULL;
    s_pending = GEST_NONE;
    s_pending_swipe = NULL;
}

void panel_gesture_start(int w, int h, int dpi, bool round)
{
    gest_panel_t p = { .w = w, .h = h, .dpi = LUMILANG_PX(dpi), .round = round };
    gest_init(&s_g, &p);
    gest_pan_init(&s_pan, &p);

    if (lumilang_pointer_reads(0)) {
        lumilang_input_filter(read_cb);

        /* And how often it is asked, which is the number this whole feature
         * turned out to rest on. @req UI-3
         *
         * LumiLang's pointer clock starts at LV_DEF_REFR_PERIOD, which is
         * 33 ms unless a project says otherwise and which nothing here did.
         * At that rate the first sample of a stroke can be 6.6 mm inside the
         * glass before anything looks - GEST_STRIP_MM is 4 - so gest_edge_at()
         * answers NONE and the gesture never starts. Measured on the bench: 7
         * of 16 identical bottom-edge swipes did nothing at all, and the ones
         * that did start measured their travel from the wrong place and
         * cancelled short. gesture.h carries the derivation.
         *
         * It is set here rather than in sdkconfig because LV_DEF_REFR_PERIOD
         * is also the *display* refresh period, and the display has no reason
         * to redraw at the rate a finger has to be watched at. Two rates, two
         * timers, one line. */
        lumilang_pointer_reads(GEST_SAMPLE_MS);
    }
    s_started = true;

    /* Machine-readable, because the harness has to be able to assert that an
     * image has gestures and what size its strips are - and because a person
     * reading a boot log should be able to see that something is watching the
     * pointer. A privilege nobody can see is a privilege nobody audits. */
    printf("@@GEST {\"strip\":%d,\"claim\":%d,\"commit\":%d,\"cancel\":%d,"
           "\"fling\":%d,\"sample_ms\":%d,\"dpi\":%d,\"round\":%s}\n",
           (int) s_g.strip_px, (int) s_g.claim_px, (int) s_g.commit_px,
           (int) s_g.cancel_px, (int) s_g.fling_px_s, GEST_SAMPLE_MS,
           dpi, round ? "true" : "false");
    fflush(stdout);
}

void panel_gesture_enable(bool on)
{
    s_on = on;
    if (!on) {
        /* Drop any stroke in flight rather than leaving the state machine
         * half-way through one that will never be released. */
        drop_stroke();
        /* And give back anything the bottom strip was holding still. A stroke
         * abandoned here never sees its release sample, and a list that stayed
         * pinned would read as a list that had stopped working. @req UI-5 */
        lumilang_scroll_hold(false);
        handle_kill();
    }
}

int panel_gesture_inset(void)
{
    return s_started ? (int) s_g.strip_px : 0;
}

/*
 * ------------------------------------------------------------- the handle --
 *
 * What a person sees while an edge gesture is happening: a follower drawn at
 * the stroke's origin (the system saw the touch), growing along gest_dir()
 * (which way) with a length that tracks the travel (how far). Seen: a faint undirected dot, as the direction is unknown
 * before GEST_CLAIM_MM (gest_handle_visible() keeps a tap from showing one).
 * Claimed: a capsule along the direction. Will act: solid past GEST_COMMIT_MM,
 * its outer ring doubled. Leaving: a fade, for a commit and a cancel alike.
 */

/* The fill's opacity is the progress: 70 % at the claim, rising by thirds, solid at
 * the commit threshold. Over an arbitrary app screen the shape keeps its legibility from
 * two rings in the palette's furthest-apart tokens, `bg` inside and `fg`
 * outside: whatever is behind it is far from one of them. The fade is the
 * node's own `opacity`, which draws no layer. A display class (#41) may later
 * ask for the opaque form, or for no follow at all on e-paper. */

/* The handle and the "already home" pill, one document in its layer (screens/sys_gesture.lumi.json): a sample
 * patches its state, never its text.
 * Rings are 0.5 mm borders, so the boxes step by 1 mm and the doubled ring covers the outer one; 2.5 mm radii are half
 * the 5 mm thickness. The fill steps by `fill` (0 seen; 1 to 3 claimed, by thirds of the way to the commit), as a
 * records node reads no bound opacity. */
#define HANDLE_LAYER "sys_gesture"

/* What the layer's document is told: the handle's box (its centre in hundredths of a percent of the glass), its fill,
 * step, mark and second ring, whether it is up, and whether the pill is. Kept, so the way out fades the handle drawn last. */
typedef struct {
    int32_t centre_x, centre_y, width, height, fill;
    const char *mark;   /* a literal: compared by address */
    bool up, go, shown;
    uint8_t said;       /* panel_say_t */
} handle_state_t;
static handle_state_t s_handle = { .mark = "" }, s_drawn;
static bool s_handle_loaded, s_handle_refused;   /* refused: tried again by the next stroke, not by every sample */

/* A stroke's device pixels as the document's, rounded: a 2x panel draws each twice (DEV-19). @req APP-3 */
static int32_t document_pixels(int32_t device)
{
    return LUMILANG_UNPX(device + LUMILANG_PX(1) / 2);
}

/* @lv-obj-del GS2 handle_paint: lv_obj_set_pos lv_obj_set_size lv_obj_set_style_bg_opa lv_obj_set_style_border_opa -> handle_patch */
/* @lv-obj-del GS2 handle_paint: lv_obj_set_style_outline_opa lv_obj_set_style_text_opa -> handle_patch */
/* @lv-obj-del GS2 handle_build,anim_gone_cb,handle_leave: lv_obj_create lv_obj_remove_flag*2 lv_obj_add_flag lv_obj_has_flag -> handle_patch */
/* @lv-obj-del GS2 handle_build: lv_obj_set_style_pad_all lv_obj_set_user_data*2 lv_obj_center -> handle_patch */
/* @lv-obj-del GS2 handle_rings: lv_obj_set_style_border_width lv_obj_set_style_border_color lv_obj_set_style_outline_width -> handle_patch */
/* @lv-obj-del GS2 handle_rings: lv_obj_set_style_outline_color lv_obj_set_style_outline_pad lv_obj_set_style_outline_opa -> handle_patch */
/* A sample that changed nothing patches nothing; one that did is the document's next state. @req UI-162 */
static void handle_patch(void)
{
    if ((s_handle_loaded || s_handle_refused) && !memcmp(&s_handle, &s_drawn, sizeof s_handle)) return;
    char state[160];
    snprintf(state, sizeof state,
             "{\"up\":%d,\"go\":%d,\"said\":%d,\"shown\":%d,\"x\":%d.%02d,\"y\":%d.%02d,\"w\":%d,\"h\":%d,\"fill\":%d,\"mark\":\"%s\"}",
             s_handle.up, s_handle.go, s_handle.said, s_handle.shown, (int) (s_handle.centre_x / 100), (int) (s_handle.centre_x % 100),
             (int) (s_handle.centre_y / 100), (int) (s_handle.centre_y % 100), (int) document_pixels(s_handle.width),
             (int) document_pixels(s_handle.height), (int) s_handle.fill, s_handle.mark);
    s_drawn = s_handle;
    if (s_handle_loaded && lumilang_layer_patch(HANDLE_LAYER, state) != LUMILANG_ERR_INVALID_STATE) return;
    if (s_handle_refused) return;
    lumilang_report_t report;   /* first use, or the layer lost it */
    s_handle_loaded = builtin_layer_load(HANDLE_LAYER, state, &report) == LUMILANG_OK;
    s_handle_refused = !s_handle_loaded;
    if (s_handle_refused) ESP_LOGW(TAG, "the gesture handle's document was refused");
}

/* Off now, with no transition, the pill too: the escapes switched off, or the panel dark under a stroke never released. */
static void handle_kill(void)
{
    s_handle.said = PANEL_SAY_NOTHING;
    s_handle.up = s_handle.shown = s_handle_loaded = s_handle_refused = false;
    s_said_until = s_gone_until = 0;
    /* @lv-obj-del GS2 handle_kill.arm: lv_obj_add_flag -> lumilang_layer_close */
    lumilang_layer_close(HANDLE_LAYER);
}

/* Which chevron. Derived from the direction rather than from the edge, so the
 * round panel's radial answer picks the same symbol a rectangle would at the
 * same angle - and so there is one place that turns a direction into a mark. */
static const char *handle_symbol(int32_t dx, int32_t dy)
{
    if (dx == 0 && dy == 0) {
        return "";
    }
    int32_t ax = dx < 0 ? -dx : dx;
    int32_t ay = dy < 0 ? -dy : dy;
    if (ax >= ay) {
        return dx > 0 ? LV_SYMBOL_RIGHT : LV_SYMBOL_LEFT;
    }
    return dy > 0 ? LV_SYMBOL_DOWN : LV_SYMBOL_UP;
}

/* The handle's box at (`x`, `y`), held on the glass: a stroke starts in a strip, so the cross-axis half can hang off a
 * corner. Its centre goes to the document in hundredths of a percent of the glass. */
static void handle_place(int32_t x, int32_t y, int32_t width, int32_t height)
{
    int32_t glass_width = s_g.panel.w, glass_height = s_g.panel.h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + width > glass_width) x = glass_width - width;
    if (y + height > glass_height) y = glass_height - height;
    s_handle.centre_x = ((2 * x + width) * 5000 + glass_width / 2) / glass_width;
    s_handle.centre_y = ((2 * y + height) * 5000 + glass_height / 2) / glass_height;
    s_handle.width = width;
    s_handle.height = height;
}

static void handle_show(void)
{
    /* 5 mm thick and not TOUCH.md rule 1's 7 mm: nothing is tapped here. It is
     * sized against the strip, a little wider than GEST_STRIP_MM's 4 mm, with a
     * floor for a panel dense enough that 5 mm is a handful of pixels. */
    int32_t across = mm(5);
    if (across < 8) across = 8;

    int32_t direction_x, direction_y, x, y, width, height;
    gest_dir(&s_g, &direction_x, &direction_y);
    bool directed = (s_g.phase == GEST_PHASE_DRAG);
    bool go = gest_will_commit(&s_g);
    if (!directed) {
        width = height = across;
        x = s_g.sx - across / 2;
        y = s_g.sy - across / 2;
        s_handle.fill = 0;
        direction_x = direction_y = 0;
    } else {
        int32_t length = s_g.travel, longest = s_g.commit_px + mm(2);
        if (length < across) length = across;
        if (length > longest) length = longest;
        bool sideways = direction_x != 0;
        width = sideways ? length : across;
        height = sideways ? across : length;
        x = direction_x > 0 ? s_g.sx : direction_x < 0 ? s_g.sx - length : s_g.sx - across / 2;
        y = sideways ? s_g.sy - across / 2 : direction_y > 0 ? s_g.sy : s_g.sy - length;
        int32_t third = 1 + 3 * gest_progress(&s_g) / 1000;
        s_handle.fill = third > 3 ? 3 : third;
    }

    handle_place(x, y, width, height);
    s_handle.go = go;
    s_handle.mark = directed ? handle_symbol(direction_x, direction_y) : "";
    if (!s_handle.up) s_handle_refused = false;
    s_handle.up = s_handle.shown = true;
    s_gone_until = 0;
    /* @lv-obj-del GS2 handle_show.arm: lv_obj_set_style_bg_color lv_obj_set_style_radius lv_obj_set_style_text_color -> handle_patch */
    /* @lv-obj-del GS2 handle_show.arm: lv_obj_remove_flag lv_obj_move_foreground -> handle_patch */
    handle_patch();
}

/* DEV-9: a gesture that silently does nothing is the failure to avoid. Back
 * from the home screen with an empty stack has nowhere to go, and saying so is
 * the whole of the answer - a person who gets no response concludes the panel
 * missed the gesture and does it again, harder. Centred, not under the finger
 * (TOUCH.md rule 4: feedback under the point of contact is invisible). */
/* The pill in the gesture layer, over whatever is on the glass. */
void panel_gesture_say(panel_say_t what, uint32_t ms)
{
    if (!s_on) return;   /* a trial of board settings or an update has the glass @req HW-73 @req OTA-14 */
    s_handle_refused = false;   /* a message is worth another try */
    s_handle.said = what;
    /* @lv-obj-del GS2 say_home.arm: lv_obj_create lv_obj_remove_flag*3 lv_obj_set_style_border_width lv_obj_set_style_pad_all lv_obj_set_size -> handle_patch */
    /* @lv-obj-del GS2 say_home.arm: lv_obj_set_style_bg_color lv_obj_set_style_bg_opa lv_obj_set_user_data -> handle_patch */
    /* @lv-obj-del GS2 say_home.arm: lv_obj_center lv_obj_set_style_text_color -> handle_patch */
    /* @lv-obj-del GS2 say_home.arm: lv_obj_get_child lv_obj_set_style_radius lv_obj_align lv_obj_move_foreground -> handle_patch */
    handle_patch();
    s_said_until = now_ms() + ms;
}

void panel_gesture_ready(void)
{
    if (!PANEL_WAITS_FOR_ROOM || !s_handle_refused) return;
    s_handle_refused = false;
    handle_patch();
}

panel_say_t panel_gesture_saying(void) { return s_handle.said; }

static void press_ends_wait(void)
{
    if (!PANEL_WAITS_FOR_ROOM || s_handle.said != PANEL_SAY_OPENING) return;
    s_handle.said = PANEL_SAY_NOTHING;
    s_said_until = 1;   /* the service takes the pill off */
}

static void say_home(void)
{
    if (panel_display_is_epd()) return;   /* @req UI-101: the pill and its going cost two refreshes to say nothing */
    panel_gesture_say(PANEL_SAY_HOME, SAID_MS);
}

/* ------------------------------------------------------------------- act --- */

/* What is on the glass, in front of whatever the plugin runtime thinks. The
 * settings sheet and the provisioning screen are the panel's own, and back has
 * to unwind them before it starts navigating a set the person cannot even see.
 * Returns true if it dealt with the gesture itself. */
static bool core_screen_back(void)
{
    if (display_test_active()) {   /* @req UI-118 */
        display_test_stop();
        return true;
    }
    if (display_options_active()) {   /* @req UI-119 */
        display_options_close();
        return true;
    }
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
    if (lumilang_back()) {   /* the keyboard, or a dismissible layer, before the app @req UI-111 */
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
    case PLUG_BACK_NOWHERE: say_home(); break;
    }
}

/* Home is a destination, so it clears everything in front of the set on its
 * way there rather than unwinding one layer at a time. */
static void do_home(void)
{
    display_test_stop();   /* @req UI-118 */
    display_options_close();   /* @req UI-119 */
    bool covered = ui_settings_visible() || ui_settings_handed_off();
    if (covered) {
        ui_settings_hide();
        ui_settings_took_back();
    }
    if (!covered && plug_at_home()) {
        say_home();
    } else {
        plug_home();
    }
}

/* A committed stroke in a direction the document claimed is its verb, not
 * back or home; the settings sheet's Home is then the way out. @req UI-53 */
static bool forward_swipe(void)
{
    const char *swipe = s_pending_swipe;
    s_pending_swipe = NULL;
    return swipe && !ui_settings_visible() && !ui_settings_handed_off() &&
           lumilang_swipe(swipe);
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
    s_pending_swipe = NULL;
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

static void (*s_presence_watcher)(void);

void presence_watcher_set(void (*watcher)(void))
{
    s_presence_watcher = watcher;
}

#if CONFIG_BOARD_IO_MOTION
static wake_motion_poll_t s_motion_poll;

void panel_motion_set(wake_motion_poll_t moved)
{
    s_motion_poll = moved;
}
#endif

void panel_gesture_notify(void)
{
    if (s_presence_watcher) {
        s_presence_watcher();   /* @req DEV-47 */
    }
}

panel_present_t panel_present(void)
{
    return wake_state(&s_w);
}

uint32_t panel_quiet_ms(void)
{
    if (ui_settings_visible() || ui_settings_handed_off()) {
        return 0;
    }
    return now_ms() - s_w.seen_ms;
}

uint32_t panel_present_since_seconds(void)
{
    return wake_since_seconds(&s_w, now_ms());
}

bool panel_wake_remote(void)
{
    return wake_remote(&s_w, now_ms());
}

bool panel_screen_on(uint32_t hold_s)
{
    return wake_light(&s_w, (hold_s > PANEL_SCREEN_HOLD_MAX_S ? PANEL_SCREEN_HOLD_MAX_S : hold_s) * 1000u, now_ms());
}

void panel_screen_off(void)
{
    wake_dark(&s_w, now_ms());
}

bool panel_screen_timeouts(uint32_t dim_s, uint32_t off_s)
{
    dim_s = dim_s > PANEL_SCREEN_TIMEOUT_MAX_S ? PANEL_SCREEN_TIMEOUT_MAX_S : dim_s;
    off_s = off_s > PANEL_SCREEN_TIMEOUT_MAX_S ? PANEL_SCREEN_TIMEOUT_MAX_S : off_s;
    if (off_s && dim_s >= off_s) {
        dim_s = 0;   /* off wins where they overlap: the rule panel_pref_timeout_load() applies at boot */
    }
    if (dim_s * 1000u == s_w.dim_ms && off_s * 1000u == s_w.off_ms) {
        return true;   /* flash only on a change */
    }
    bool stored = panel_pref_timeout_store((int) dim_s, (int) off_s) == ESP_OK;
    if (stored) {   /* applied only once stored, so a repeat after a failed write tries again */
        wake_set_timers(&s_w, dim_s * 1000u, off_s * 1000u);
        if (s_presence_watcher) {
            s_presence_watcher();   /* health carries the timers: say them now @req DEV-18 */
        }
    }
    return stored;
}

void panel_screen_state(uint32_t *dim_s, uint32_t *off_s, uint32_t *held_s)
{
    *dim_s = s_w.dim_ms / 1000u;
    *off_s = s_w.off_ms / 1000u;
    *held_s = (wake_held_ms(&s_w, now_ms()) + 999u) / 1000u;
}

bool panel_idle_key(void)
{
    return wake_key(&s_w, now_ms());
}

bool panel_updating(void)
{
    return wake_state(&s_w) != PANEL_PRESENT_OFF;
}

/* What a state costs this panel, a property of the panel and not a constant. @req UI-13
 * Off is the light going out on a backlit LCD and only stopped updates on a reflective one, where "turn the backlight off"
 * would do nothing: so the refresh timer pauses everywhere and the light switches only where panel_darkens() says there is
 * one. Dim is a share of the person's level on a board that dims (panel_backlight_dim()) and only a state elsewhere. */
static void present_apply(panel_present_t was, panel_present_t p)
{
    lv_display_t *d = lv_display_get_default();
    lv_timer_t *refr = d ? lv_display_get_refr_timer(d) : NULL;

    if (p != PANEL_PRESENT_OFF) {
        panel_backlight_dim(p == PANEL_PRESENT_DIM);   /* @req UI-120: off keeps the dim share, so the light never jumps to full on its way out */
    }
    if (p == PANEL_PRESENT_OFF) {
        lumilang_focus_cancel_edit();   /* @req UI-100: an edit nobody finished does not outlive the screen on */
        if (refr) {
            lv_timer_pause(refr);
        }
        if (s_darkens && panel_display_light) {
            panel_display_light(false);   /* @req HW-176 */
        }
        /* And whatever the recogniser was half-way through is dropped rather
         * than left waiting for a release that is now going to be eaten. Same
         * argument as panel_gesture_enable(false) makes. */
        drop_stroke();
        handle_kill();
    } else if (was == PANEL_PRESENT_OFF) {
        /* Only out of off: a redraw between active and dim changes no pixel and
         * costs an e-paper refresh (UI-97). Drawing first, light second. */
        if (refr) {
            lv_timer_resume(refr);
        }
        /* @lv-obj-del GS2 present_apply.arm: lv_obj_invalidate -> lumilang_redraw */
        lumilang_redraw();
        if (s_darkens && panel_display_light) {
            panel_display_light(true);
        }
    }

    /* Machine-readable for the same reason @@GEST is: a panel that has decided
     * to stop showing anything should say so where a person reading a boot log
     * and a harness reading a stream can both see it. */
    printf("@@PRESENT {\"state\":\"%s\",\"off\":\"%s\"}\n",
           wake_present_name(p), s_darkens ? "dark" : "held");
    fflush(stdout);
    ESP_LOGI(TAG, "panel is %s", wake_present_name(p));
    if (s_presence_watcher) {
        s_presence_watcher();   /* @req DEV-18 */
    }
}

/* A committed page drag: the document's own swipe, as an edge stroke's. @req UI-98 */
static void pan_service(void)
{
    const char *pan = s_pan_swipe;
    s_pan_swipe = NULL;
    if (pan && !ui_settings_visible() && !ui_settings_handed_off()) {
        lumilang_swipe(pan);
    }
}

/* The sensors that light the screen, each in an image that reads one. @req DEV-44 @req DEV-71 */
static void sensors_service(void)
{
#if CONFIG_BOARD_IO_MOTION
    wake_poll_motion(&s_w, s_motion_poll, now_ms());
#endif
#if CONFIG_PANEL_SENSOR_PRESENCE && !PANEL_SIM
    presence_sensor_service(&s_w, now_ms());   /* the emulated panel has no sensor GPIO */
#endif
}

void panel_gesture_service(void)
{
    ui_settings_service();   /* @req OTA-18 */
    panel_theme_service();   /* @req UI-194 */
    panel_backlight_service();   /* @req UI-120 */

    if (!s_started) {
        return;
    }

    display_test_service(&s_w, now_ms());   /* @req UI-118: before the timeout, which it holds off */
    display_options_service();   /* @req UI-119: after the test's, a pass behind an overlay it closed */

    /* The motion and presence sensors, then the timeout, before anything is drawn or acted on. @req DEV-44 @req UI-13 */
    sensors_service();
    panel_present_t now = wake_tick(&s_w, now_ms());
    if (now != s_applied) {
        panel_present_t was = s_applied;
        s_applied = now;
        present_apply(was, now);
    }

    if (s_said_until && now_ms() >= s_said_until) {
        s_said_until = 0;
        s_handle.said = PANEL_SAY_NOTHING;
        /* @lv-obj-del GS2 panel_gesture_service.arm: lv_obj_add_flag -> handle_patch */
        handle_patch();
    }

    /* The handle. `gest_handle_visible()` and not "phase is DRAG": the mark
     * comes up on the first movement inside a strip, before the claim, and a
     * tap never produces one. The end of a stroke is detected exactly once
     * here, because COMMIT and CANCEL persist until the next press. */
    if (gest_handle_visible(&s_g)) {
        handle_show();
    } else if (s_handle.up) {
        s_handle.up = false;
        s_gone_until = now_ms() + GONE_MS;
        handle_patch();
    } else if (s_gone_until && now_ms() >= s_gone_until) {
        s_gone_until = 0;
        s_handle.shown = false;
        handle_patch();
    }

    pan_service();

    gest_action_t a = s_pending;
    if (a == GEST_NONE) {
        return;
    }
    s_pending = GEST_NONE;

    switch (forward_swipe() ? GEST_NONE : a) {
    case GEST_BACK:
        do_back();
        break;
    case GEST_HOME:
        do_home();
        break;
    case GEST_SETTINGS:
        ui_settings_show();
        break;
    default:
        break;
    }
    ESP_LOGD(TAG, "gesture %d acted", (int) a);
}
