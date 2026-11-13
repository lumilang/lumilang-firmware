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

#include "display_options.h"
#include "display_test.h"
#include "lumilang.h"
#include "lumilang_colors.h"
#include "lumilang_input.h"
#include "gesture.h"
#include "panel.h"
#include "panel_backlight.h"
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

static lv_obj_t *s_overlay;      /* the gesture handle, on the top layer */
static lv_obj_t *s_glyph;        /* the chevron inside it */
static lv_obj_t *s_said;         /* the "already home" pill */

/* The handle is defined below, next to the rest of the drawing, but two of the
 * paths that must take it off the glass with no ceremony - the escapes being
 * switched off, and the panel going dark under a stroke that will never be
 * released - are above it. */
static void handle_kill(void);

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
static bool claims_back(lv_obj_t *obj, int32_t x, int32_t y)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_USER_1)) {
        /* A shaped drag claims its shape, not its box. @req UI-88 */
        lv_point_t p = { x, y };
        return lv_obj_hit_test(obj, &p);
    }
    return false;
}

/* Whether `pred` holds for any node under the point, walking down from `obj`. */
static bool any_at(lv_obj_t *obj, int32_t x, int32_t y, bool (*pred)(lv_obj_t *, int32_t, int32_t))
{
    if (!obj) {
        return false;
    }
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    if (x < a.x1 || x > a.x2 || y < a.y1 || y > a.y2) {
        return false;                      /* nothing below it can contain the point */
    }
    if (pred(obj, x, y)) {
        return true;
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < n; i++) {
        if (any_at(lv_obj_get_child(obj, i), x, y, pred)) {
            return true;
        }
    }
    return false;
}

static bool excluded_at(lv_obj_t *obj, int32_t x, int32_t y)
{
    return any_at(obj, x, y, claims_back);
}

/* Does a container that scrolls sideways, and has somewhere to scroll to, own the point? The screen is
 * scrollable in LVGL by default; one whose content fits owns nothing, so the content is asked. @req UI-98 */
static bool scrolls_sideways(lv_obj_t *obj, int32_t x, int32_t y)
{
    (void) x;
    (void) y;
    return lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE) && (lv_obj_get_scroll_dir(obj) & LV_DIR_HOR) &&
           (lv_obj_get_scroll_left(obj) > 0 || lv_obj_get_scroll_right(obj) > 0);
}

/* The screen's content moved sideways by dx: its children, as the screen itself
 * is the display's and does not move. */
static void slide(lv_obj_t *scr, int32_t dx)
{
    uint32_t n = scr ? lv_obj_get_child_count(scr) : 0;
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_set_style_translate_x(lv_obj_get_child(scr, i), dx, 0);
    }
}

/* Whom a press there leaves the drag to: an edge strip, a screen that turns no pages, a control or a scroller. */
static bool pan_owned(lv_obj_t *scr, int32_t x, int32_t y)
{
    return gest_edge_at(&s_g, x, y) != GEST_EDGE_NONE || !lumilang_swipe_verb("left") || !lumilang_swipe_verb("right") ||
           excluded_at(scr, x, y) || any_at(scr, x, y, scrolls_sideways);
}

/* The page drag, one sample: the screen follows the finger while it is
 * claimed, and a commit leaves the document's own swipe pending, as an edge
 * stroke's does. A screen that does not turn pages never starts one. @req UI-98 */
static void pan_feed(lv_indev_t *indev, int32_t x, int32_t y, bool pressed, uint32_t t, bool press_edge)
{
    lv_obj_t *scr = lv_screen_active();
    if (s_g.phase == GEST_PHASE_DRAG) {
        return;                                 /* an edge stroke has it */
    }
    bool owned = press_edge && pan_owned(scr, x, y);
    if (!press_edge && s_pan.phase != GEST_PHASE_WATCH && s_pan.phase != GEST_PHASE_DRAG && pressed) {
        return;
    }
    gest_phase_t before = s_pan.phase;
    gest_phase_t phase  = gest_pan_feed(&s_pan, x, y, pressed, t, owned);
    if (phase == GEST_PHASE_DRAG) {
        if (before != GEST_PHASE_DRAG && s_g.phase != GEST_PHASE_DRAG) {
            lv_indev_wait_release(indev);       /* the document's press is lost, never a click */
            s_claimed = true;
        }
        slide(scr, s_pan.dx);
    } else if (before == GEST_PHASE_DRAG) {
        slide(scr, 0);
        if (gest_pan_step(&s_pan)) {
            s_pan_swipe = gest_pan_step(&s_pan) > 0 ? "left" : "right";
        }
    }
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

/* Both layers' scrolling objects, and LumiLang's record scrollers, which carry no flag. */
static void hold_scrollables(bool hold)
{
    void (*walk)(lv_obj_t *) = hold ? pin_scrollables : unpin_scrollables;
    walk(lv_screen_active());
    walk(lv_layer_top());
    lumilang_scroll_hold(hold);
}

/* ----------------------------------------------------------- the pointer --- */

/* @req UI-101: a finger is the pointer, and the ring belongs to the keys. */
static void touch_hides_ring(bool pressed)
{
    if (pressed) lumilang_focus_ring(false);
}

static void read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    /* The board's own reader first: this wraps it, it does not replace it. */
    if (s_inner) {
        s_inner(indev, data);
    }

    bool pressed = (data->state == LV_INDEV_STATE_PRESSED);
    touch_hides_ring(pressed);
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
        hold_scrollables(true);
    } else if (!pressed && s_g.down) {
        hold_scrollables(false);
    }

    gest_phase_t before = s_g.phase;
    gest_phase_t phase  = gest_feed(&s_g, x, y, pressed, t, excl);
    pan_feed(indev, x, y, pressed, t, press_edge);

    if (phase == GEST_PHASE_DRAG && before != GEST_PHASE_DRAG) {
        /* The moment the stroke changes hands. LVGL's own primitive for it:
         * the widget under the finger gets PRESS_LOST instead of a click, and
         * every further PRESSED sample is dropped until the finger lifts. */
        lv_indev_wait_release(indev);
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
        slide(lv_screen_active(), 0);
    }
    gest_pan_feed(&s_pan, 0, 0, false, now_ms(), false);
    s_pan_swipe = NULL;
    s_pending = GEST_NONE;
    s_pending_swipe = NULL;
}

void panel_gesture_start(lv_indev_t *indev, int w, int h, int dpi, bool round)
{
    gest_panel_t p = { .w = w, .h = h, .dpi = LUMILANG_PX(dpi), .round = round };
    gest_init(&s_g, &p);
    gest_pan_init(&s_pan, &p);

    s_indev = indev;
    if (indev) {
        s_inner = lv_indev_get_read_cb(indev);
        lv_indev_set_read_cb(indev, read_cb);

        /* And how often it is asked, which is the number this whole feature
         * turned out to rest on. @req UI-3
         *
         * LVGL creates a pointer's read timer at LV_DEF_REFR_PERIOD, which is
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
        lv_timer_t *rt = lv_indev_get_read_timer(indev);
        if (rt) {
            lv_timer_set_period(rt, GEST_SAMPLE_MS);
        }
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
        hold_scrollables(false);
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
 * What a person sees while an edge gesture is happening, and the only feedback
 * there is before they let go.
 *
 * It used to be a fixed chevron pinned to the middle of the edge, the same
 * size and the same place whatever the stroke did. That is a decoration: it
 * says a gesture is in progress and nothing else. This one is a **follower**,
 * and the three things it says are the three things a person needs:
 *
 *   where  - it is drawn at the stroke's origin, so it appears under the
 *            thumb. That is the single most useful thing an edge gesture can
 *            communicate - *the system saw your touch* - and a handle at a
 *            fixed position cannot say it. It is also a live diagnostic: if
 *            the origin is ever wrong again, the handle appears somewhere the
 *            finger is not and it is visible rather than merely felt.
 *   which  - it grows along gest_dir(), the direction the stroke is going. On
 *            a round panel that is the arc normal and not a screen axis, which
 *            is why the direction comes from the recogniser rather than from a
 *            second copy of the edge test here.
 *   how far- its length tracks the travel, so the distance still to go is a
 *            length rather than a number nobody is looking at.
 *
 * ------------------------------------------------------------- four states
 *
 *   1. seen      the finger moved inside a strip but the stroke is not
 *                claimed. An undirected dot: the direction genuinely is not
 *                known until GEST_CLAIM_MM, and an arrow that picks one and
 *                changes its mind is worse than a mark that waits. It appears
 *                on movement rather than on the press, because a press in a
 *                strip is invisible by construction and most of them are taps
 *                - gest_handle_visible() is where that rule lives.
 *   2. claimed   the direction is known. A capsule that grows along it.
 *   3. will act  past GEST_COMMIT_MM. Fully opaque and in `fg` rather than
 *                `accent`: let go and this happens.
 *   4. leaving   the two ways a stroke ends are different events and must not
 *                look the same. A commit nudges forward and fades, handing
 *                over to the screen change arriving behind it; a cancel
 *                **retreats toward the edge it came from** and fades, which
 *                says *not this time* in the direction that explains why.
 *
 * ------------------------------------------------------------- translucency
 *
 * The fill is translucent and it carries information rather than being
 * decoration: it starts at 70% when the stroke is claimed and reaches full
 * opacity exactly at the commit threshold, so how solid the handle looks *is*
 * how close the gesture is to firing. That is a thing a fixed handle cannot
 * tell you at all.
 *
 * `bg_opa` and not `opa`, and never `opa_layered`. The measured figures in
 * this project: `bg_opa` costs 8 bytes of LVGL heap; `opa_layered` costs
 * 60,712 of 62,144 and 2.6x the frame time, which is unaffordable on anything
 * that redraws while a finger moves. Plain `opa` on the container would be
 * multiplied down into the label and fade the chevron with the fill, which is
 * the opposite of what is wanted here.
 *
 * The risk this has to design around is that a translucent shape sits over an
 * *arbitrary* app screen, so its contrast is not a property that can be
 * checked once. That is a real argument and it is why the old handle was
 * opaque - and being opaque was never enough on its own. Rendered over a
 * near-white document, the old "will commit" state - a solid fill in `fg` -
 * disappeared completely: `fg` and `accent` are chosen to contrast with the
 * *theme's* ground, and an app screen is not the theme's ground. The whole
 * shape vanished and only the chevron was left. That render is in the report;
 * it is the reason for what follows.
 *
 * So the shape is ringed twice, in the two tokens the palette guarantees are
 * furthest apart: an inner hairline in `bg` and an outer one in `fg`. Whatever
 * is behind the handle, it cannot be close to both, so one of the two rings
 * always reads. That is a guarantee rather than a hope, and it costs two
 * style properties and no layer. Elevation stated as a line rather than as a
 * shadow.
 *
 * It also means the fill never has to carry legibility, which frees it to
 * carry the progress instead - and it is why the fill stays `accent` from the
 * first contact to the commit rather than switching to `fg` at the threshold.
 * A colour swap that can vanish is not a state change; opacity plus a
 * thickening ring is one, and neither half can disappear.
 *
 * No backdrop blur is available in the software renderer, so frosted glass is
 * not on the table. A short gradient along the travel axis would be - this is
 * the one element small enough to be inside the 32 px band where LVGL's
 * gradients are measurably clean - and it is deliberately not used: the
 * opacity ramp is already carrying the progress signal and a second encoding
 * of the same thing is noise.
 *
 * ------------------------------------------------------------- and the rest
 *
 * **This stays raw LVGL and that is the right answer**, which is worth writing
 * down because everything else in this panel is becoming a LumiLang document.
 * Following a stroke means restyling at the input rate; a document render is a
 * parse and a full layout, and doing one per sample is precisely what a
 * document renderer is bad at. The boundary is: chrome that is laid out once
 * is a document, chrome that tracks a finger is not.
 *
 * **A display class decides whether any of this happens** (#41). A handle that
 * follows a finger is continuous motion, and on e-paper that is a refresh
 * storm and a smear - there it must appear and disappear with no transition
 * and no follow, which is correct rather than a degradation. On a TN panel,
 * 0.3-0.5% black and a shifting off-axis colour turn a translucent overlay to
 * mud, so it wants the opaque form. IPS and AMOLED are where the translucency
 * is worth having. None of that is decided here; this file draws what it is
 * told and the note is for whoever lands #41.
 *
 * The animations are bounded, one-shot and end settled - the transitional
 * class SPEC.md §9 allows - so `render --tick N` stays byte-identical for a
 * given tick. Nothing here loops or free-runs.
 */

/* Fast in, unhurried out. Asymmetric on purpose: appearing is responsiveness
 * and disappearing is legibility, and a handle that leaves as fast as it
 * arrives reads as a blink rather than as an ending. */
#define HANDLE_IN_MS   80
#define HANDLE_OUT_MS  180

/* The live geometry, kept here rather than recomputed on the way out: once the
 * stroke has ended the recogniser's phase is COMMIT or CANCEL and its travel
 * is whatever it finished at, so the exit animates the handle that was on the
 * glass rather than one derived from state that has moved on. */
static int32_t s_hx, s_hy, s_hw, s_hh;     /* the box, before the slide */
static int32_t s_hdx, s_hdy;               /* direction, scaled to 1000 */
static int32_t s_fill_opa;                 /* what the live state asked for */
static int32_t s_alpha = LV_OPA_COVER;     /* the entry/exit multiplier */
static int32_t s_slide;                    /* px moved back along the travel axis */
static bool    s_live;                     /* was the handle up last pass */

static int32_t opa_mul(int32_t base, int32_t a)
{
    return base * a / 255;
}

static void handle_paint(void)
{
    if (!s_overlay) {
        return;
    }
    /* Positive slide retreats along -direction, which is back toward the edge
     * the stroke came from; a commit uses a negative one, which is a nudge the
     * way the gesture was going. */
    int32_t ox = -s_hdx * s_slide / 1000;
    int32_t oy = -s_hdy * s_slide / 1000;
    lv_obj_set_pos(s_overlay, s_hx + ox, s_hy + oy);
    lv_obj_set_size(s_overlay, s_hw, s_hh);
    lv_obj_set_style_bg_opa(s_overlay, opa_mul(s_fill_opa, s_alpha), 0);
    lv_obj_set_style_border_opa(s_overlay, opa_mul(LV_OPA_COVER, s_alpha), 0);
    lv_obj_set_style_outline_opa(s_overlay, opa_mul(LV_OPA_COVER, s_alpha), 0);
    if (s_glyph) {
        lv_obj_set_style_text_opa(s_glyph, opa_mul(LV_OPA_COVER, s_alpha), 0);
    }
}

static void anim_alpha_cb(void *v, int32_t a)
{
    (void) v;
    s_alpha = a;
    handle_paint();
}

static void anim_slide_cb(void *v, int32_t d)
{
    (void) v;
    s_slide = d;
    handle_paint();
}

static void anim_gone_cb(lv_anim_t *a)
{
    (void) a;
    if (s_overlay) {
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

static void handle_anims_stop(void)
{
    lv_anim_delete(&s_alpha, anim_alpha_cb);
    lv_anim_delete(&s_slide, anim_slide_cb);
}

/* Off now, with no transition. For the paths that are not an ending a person
 * is watching: the escapes being switched off, and the panel going dark under
 * a stroke that will never be released. */
static void handle_kill(void)
{
    handle_anims_stop();
    s_live  = false;
    s_alpha = LV_OPA_COVER;
    s_slide = 0;
    if (s_overlay) {
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

static void handle_build(void)
{
    if (s_overlay) {
        return;
    }
    s_overlay = lv_obj_create(lv_layer_top());
    /* Not clickable, and not scrollable. An overlay that takes a tap is
     * precisely the swallowing bug lumilang.c had to fix in every layout
     * container: the press reaches the thing underneath, it highlights,
     * and nothing happens. TOUCH.md rule 2. */
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(s_overlay, 0, 0);
    lv_obj_set_user_data(s_overlay, (void *) "sys_gesture");
    s_glyph = lumilang_text_create(s_overlay);
    lv_obj_center(s_glyph);
    lv_obj_set_user_data(s_glyph, (void *) "sys_gesture_mark");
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

/* The two rings, and the whole of the legibility guarantee. `bg` inside and
 * `fg` outside are the furthest-apart pair the palette has, so whatever is
 * behind the handle, one of them contrasts with it. The outer one thickens at
 * the commit threshold, which is the second cue - after the fill reaching full
 * opacity - that letting go now will do something. */
static void handle_rings(int32_t hair, bool go)
{
    lv_obj_set_style_border_width(s_overlay, hair, 0);
    lv_obj_set_style_border_color(s_overlay, lumilang_token("bg"), 0);
    lv_obj_set_style_outline_width(s_overlay, go ? hair * 2 : hair, 0);
    lv_obj_set_style_outline_color(s_overlay, lumilang_token("fg"), 0);
    lv_obj_set_style_outline_pad(s_overlay, 0, 0);
    lv_obj_set_style_outline_opa(s_overlay, LV_OPA_COVER, 0);
}

static void handle_show(void)
{
    bool first = !s_live;
    handle_build();

    /* How thick the mark is. 5 mm and not the 7 mm of TOUCH.md rule 1,
     * because this is not a target - nothing is tapped here, exactly as
     * nothing is tapped in the strip it advertises, and rule 1 is about what a
     * finger has to hit. It is sized against the *strip*: a little wider than
     * GEST_STRIP_MM's 4 mm, so the mark reads as belonging to the band it came
     * out of. The floor in pixels is for a panel dense enough that 5 mm is
     * still a handful of them. */
    int32_t across = mm(5);
    if (across < 8) {
        across = 8;
    }
    int32_t hair = mm(0.5);
    if (hair < 1) {
        hair = 1;
    }

    gest_dir(&s_g, &s_hdx, &s_hdy);
    bool directed = (s_g.phase == GEST_PHASE_DRAG);
    int  p  = gest_progress(&s_g);
    bool go = gest_will_commit(&s_g);

    if (!directed) {
        /* State 1: seen, but the direction is not known yet. A dot at the
         * origin, faint, and no chevron - see the header. */
        s_hw = s_hh = across;
        s_hx = s_g.sx - across / 2;
        s_hy = s_g.sy - across / 2;
        s_fill_opa = LV_OPA_40;
        s_hdx = s_hdy = 0;
    } else {
        /* States 2 and 3: a capsule from the origin along the travel, its
         * length tracking the finger up to the commit distance so that "how
         * much further" is a length and not a guess. */
        int32_t len = s_g.travel;
        int32_t min = across;
        int32_t max = s_g.commit_px + mm(2);
        if (len < min) len = min;
        if (len > max) len = max;

        if (s_hdx > 0)      { s_hw = len; s_hh = across; s_hx = s_g.sx;       s_hy = s_g.sy - across / 2; }
        else if (s_hdx < 0) { s_hw = len; s_hh = across; s_hx = s_g.sx - len; s_hy = s_g.sy - across / 2; }
        else if (s_hdy > 0) { s_hw = across; s_hh = len; s_hx = s_g.sx - across / 2; s_hy = s_g.sy; }
        else                { s_hw = across; s_hh = len; s_hx = s_g.sx - across / 2; s_hy = s_g.sy - len; }

        /* Opacity *is* the progress: 70% at the claim, solid exactly at the
         * commit threshold. */
        s_fill_opa = go ? LV_OPA_COVER : (LV_OPA_70 + (LV_OPA_COVER - LV_OPA_70) * p / 1000);
    }

    /* On the glass, whatever the origin was. A stroke starts in a strip, so
     * the cross-axis half can hang off a corner. */
    int32_t W = s_g.panel.w, H = s_g.panel.h;
    if (s_hx < 0) s_hx = 0;
    if (s_hy < 0) s_hy = 0;
    if (s_hx + s_hw > W) s_hx = W - s_hw;
    if (s_hy + s_hh > H) s_hy = H - s_hh;

    lv_obj_set_style_bg_color(s_overlay, lumilang_token("accent"), 0);
    lv_obj_set_style_radius(s_overlay, across / 2, 0);
    handle_rings(hair, go);
    lv_obj_set_style_text_color(s_glyph, lumilang_token("on-accent"), 0);
    lumilang_text_set(s_glyph, directed ? handle_symbol(s_hdx, s_hdy) : "");

    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_overlay);

    if (first) {
        handle_anims_stop();
        s_slide = 0;
        s_alpha = 0;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, &s_alpha);
        lv_anim_set_exec_cb(&a, anim_alpha_cb);
        lv_anim_set_values(&a, 0, LV_OPA_COVER);
        lv_anim_set_duration(&a, HANDLE_IN_MS);
        lv_anim_start(&a);
    }
    handle_paint();
}

/* The two endings, and they are deliberately not the same animation. */
static void handle_leave(bool committed)
{
    if (!s_overlay || lv_obj_has_flag(s_overlay, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    handle_anims_stop();
    s_alpha = LV_OPA_COVER;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_alpha);
    lv_anim_set_exec_cb(&a, anim_alpha_cb);
    lv_anim_set_values(&a, LV_OPA_COVER, 0);
    lv_anim_set_duration(&a, HANDLE_OUT_MS);
    lv_anim_set_completed_cb(&a, anim_gone_cb);
    lv_anim_start(&a);

    lv_anim_t b;
    lv_anim_init(&b);
    lv_anim_set_var(&b, &s_slide);
    lv_anim_set_exec_cb(&b, anim_slide_cb);
    lv_anim_set_duration(&b, HANDLE_OUT_MS);
    if (committed) {
        /* It worked: a short nudge the way the gesture was going, and out of
         * the way of the screen change arriving behind it. Solid on the way
         * out, and no colour swap - see the header on why the fill is never
         * asked to carry legibility. */
        s_fill_opa = LV_OPA_COVER;
        lv_anim_set_values(&b, 0, -mm(3));
    } else {
        /* It did not: retreat toward the edge it came from. The direction is
         * the explanation - this is the same axis the recogniser measured the
         * travel on, played backwards. */
        lv_anim_set_values(&b, 0, s_g.travel > 0 ? s_g.travel : mm(6));
    }
    lv_anim_start(&b);
    handle_paint();
}

/* DEV-9: a gesture that silently does nothing is the failure to avoid. Back
 * from the home screen with an empty stack has nowhere to go, and saying so is
 * the whole of the answer - a person who gets no response concludes the panel
 * missed the gesture and does it again, harder. */
static void say(const char *text)
{
    if (panel_display_is_epd()) return;   /* @req UI-101: the pill and its going cost two refreshes to say nothing */
    if (!s_said) {
        s_said = lv_obj_create(lv_layer_top());
        lv_obj_remove_flag(s_said, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(s_said, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_border_width(s_said, 0, 0);
        lv_obj_set_style_pad_all(s_said, mm(2), 0);
        lv_obj_set_size(s_said, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(s_said, lumilang_token("surface-2"), 0);
        lv_obj_set_style_bg_opa(s_said, LV_OPA_90, 0);
        lv_obj_set_user_data(s_said, (void *) "sys_said");
        lv_obj_t *line = lumilang_text_create(s_said);
        lv_obj_center(line);
        lv_obj_set_style_text_color(line, lumilang_token("fg"), 0);
    }
    lumilang_text_set(lv_obj_get_child(s_said, 0), text);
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
    case PLUG_BACK_NOWHERE: say("already home"); break;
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
        say("already home");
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
        if (lv_screen_active()) {
            lv_obj_invalidate(lv_screen_active());
        }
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

void panel_gesture_service(void)
{
    /* Before the started guard, because the sheet's cover is not a gesture -
     * it is a property of the sheet being up, and this file is where the sheet
     * goes up and comes down (GEST_SETTINGS and GEST_HOME below). It is here
     * rather than in main.c's loop for the reason a reader will ask about:
     * the loop already calls this function once a pass, and adding a second
     * call there would grow lvgl_task, which is at its complexity baseline.
     * @req UI-22 */
    ui_settings_service();
    panel_backlight_service();   /* @req UI-120 */

    if (!s_started) {
        return;
    }

    display_test_service(&s_w, now_ms());   /* @req UI-118: before the timeout, which it holds off */
    display_options_service();   /* @req UI-119: after the test's, a pass behind an overlay it closed */

    /* The timeout, before anything is drawn or acted on. @req UI-13 */
    panel_present_t now = wake_tick(&s_w, now_ms());
    if (now != s_applied) {
        panel_present_t was = s_applied;
        s_applied = now;
        present_apply(was, now);
    }

    if (s_said_until && now_ms() >= s_said_until) {
        s_said_until = 0;
        if (s_said) {
            lv_obj_add_flag(s_said, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* The handle. `gest_handle_visible()` and not "phase is DRAG": the mark
     * comes up on the first movement inside a strip, before the claim, and a
     * tap never produces one. The end of a stroke is detected exactly once
     * here, because COMMIT and CANCEL persist until the next press. */
    if (gest_handle_visible(&s_g)) {
        handle_show();
        s_live = true;
    } else if (s_live) {
        s_live = false;
        handle_leave(s_g.phase == GEST_PHASE_COMMIT);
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
