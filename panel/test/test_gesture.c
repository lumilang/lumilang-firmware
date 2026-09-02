/* @req UI-3
 * @req PLG-20
 *
 * What the system gestures do to a stroke, asked on a host in a millisecond.
 *
 * The whole reason gesture.c has no LVGL in it is this file. Recognition is
 * the part of the feature that is easy to get subtly wrong and nearly
 * impossible to see going wrong in an emulator: a threshold off by a factor of
 * the panel's density, a corner that means back on one side and settings on
 * the other, a cancel that loses to a fling. None of that is visible in a
 * screenshot and all of it is visible here.
 *
 *     cc -Wall -Wextra -Werror -o test_gesture test_gesture.c \
 *        ../main/gesture.c -I../main
 *
 * The numbers are written out in pixels rather than computed from the same
 * constants gesture.c uses. A test that derives its expectations from the code
 * it is testing proves that C is deterministic and nothing else; these are
 * worked out by hand from the millimetre figures in gesture.h and the panel's
 * stated density, so that changing a threshold fails here and has to be
 * changed here too, in the open.
 */
#include <stdio.h>
#include <string.h>

#include "gesture.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* The bench, and the small board: 320x240 at 2.4", which is 167 dpi.
 * At that density the thresholds in gesture.h are:
 *
 *    4 mm strip  = 26 px      12 mm commit  = 79 px
 *    4 mm claim  = 26 px       6 mm cancel  = 39 px
 *    6 mm fling  = 39 px      30 mm/s       = 197 px/s
 */
static const gest_panel_t BENCH = { .w = 320, .h = 240, .dpi = 167, .round = false };
/* The 1.28" round panel: 240x240 at 265 dpi, the densest small panel here. */
static const gest_panel_t ROUND = { .w = 240, .h = 240, .dpi = 265, .round = true };

static void thresholds(void)
{
    gest_t g;
    gest_init(&g, &BENCH);
    ok(g.strip_px == 26, "4 mm is 26 px at 167 dpi");
    ok(g.commit_px == 79, "12 mm is 79 px at 167 dpi");
    ok(g.fling_px_s == 197, "30 mm/s is 197 px/s");
    ok(g.cancel_px == 39, "and 6 mm is the floor nothing commits below");

    /* The same millimetres are a different number of pixels on a different
     * panel, which is the entire argument of TOUCH.md rule 1 applied to a
     * threshold instead of to a target. */
    gest_t r;
    gest_init(&r, &ROUND);
    ok(r.commit_px == 125, "12 mm is 125 px at 265 dpi - the same gesture, "
       "twice the pixels");

    /* A panel where 4 mm would be most of the screen gets a capped strip
     * rather than a screen that is mostly gesture. */
    gest_panel_t dense = { .w = 128, .h = 128, .dpi = 600, .round = false };
    gest_t d;
    gest_init(&d, &dense);
    ok(d.strip_px == 16, "4 mm at 600 dpi would be 94 px on a 128 px panel, so "
       "the strip is capped at an eighth of the short axis");
}

static void edges(void)
{
    gest_t g;
    gest_init(&g, &BENCH);

    ok(gest_edge_at(&g, 0, 120)   == GEST_EDGE_LEFT,   "the left rim is the left strip");
    ok(gest_edge_at(&g, 25, 120)  == GEST_EDGE_LEFT,   "and so is 25 px in");
    ok(gest_edge_at(&g, 26, 120)  == GEST_EDGE_NONE,   "26 px in is the app's");
    ok(gest_edge_at(&g, 319, 120) == GEST_EDGE_RIGHT,  "the right rim");
    ok(gest_edge_at(&g, 160, 0)   == GEST_EDGE_TOP,    "the top rim");
    ok(gest_edge_at(&g, 160, 239) == GEST_EDGE_BOTTOM, "the bottom rim");
    ok(gest_edge_at(&g, 160, 120) == GEST_EDGE_NONE,   "the middle is nobody's");
    ok(gest_edge_at(&g, -1, 120)  == GEST_EDGE_NONE,   "off the glass is not an edge");
    ok(gest_edge_at(&g, 320, 120) == GEST_EDGE_NONE,   "nor is one past the last column");

    /* Corners. Nearest wins, so the answer is one a person could predict from
     * where their finger is rather than from the order of four if statements. */
    ok(gest_edge_at(&g, 2, 10) == GEST_EDGE_LEFT,
       "near the top-left corner but nearer the left edge means back");
    ok(gest_edge_at(&g, 10, 2) == GEST_EDGE_TOP,
       "and nearer the top edge means settings");
    ok(gest_edge_at(&g, 5, 5) == GEST_EDGE_LEFT,
       "a dead tie at a corner goes to back, which is the cheapest to fire by "
       "accident");
}

static void round_sectors(void)
{
    gest_t g;
    gest_init(&g, &ROUND);
    /* R = 120, the inscribed square's corner is at 0.707R = 84 px. Everything
     * from there to the rim is annulus, and no document can use it. */
    ok(gest_edge_at(&g, 120, 120) == GEST_EDGE_NONE, "the centre is content");
    ok(gest_edge_at(&g, 120 - 80, 120) == GEST_EDGE_NONE,
       "80 px out is still inside the inscribed square, so still content");
    ok(gest_edge_at(&g, 120 - 100, 120) == GEST_EDGE_LEFT,
       "100 px out on the left is in the annulus, and the left sector");
    ok(gest_edge_at(&g, 120 + 100, 120) == GEST_EDGE_RIGHT, "and the right sector");
    ok(gest_edge_at(&g, 120, 120 + 100) == GEST_EDGE_BOTTOM, "below is home");
    ok(gest_edge_at(&g, 120, 120 - 100) == GEST_EDGE_TOP, "above is settings");
    /* The invariant that lets the annulus be the strip without a guard: the
     * strip cap is an eighth of the short axis, and the annulus is 29% of the
     * radius, so the annulus is always the wider of the two. */
    ok(g.strip_px <= 240 / 8, "the strip is capped at an eighth of the short axis");
    ok(120 - (120 * 707 / 1000) > g.strip_px,
       "and the annulus outside the inscribed square is wider than that, on "
       "every round panel there can be");

    /* Corners of the bounding box are not on the glass at all. */
    ok(gest_edge_at(&g, 4, 4) == GEST_EDGE_NONE,
       "a round panel has no corners, so a point in one is not an edge - it is "
       "not anywhere");
    /* The sector boundary is the 45-degree diagonal. */
    ok(gest_edge_at(&g, 120 - 80, 120 - 79) == GEST_EDGE_LEFT,
       "just inside the left quadrant of the diagonal");
    ok(gest_edge_at(&g, 120 - 79, 120 - 80) == GEST_EDGE_TOP,
       "and just the other side of it");
}

/* ------------------------------------------------------------------ strokes */

/* A press at (x,y), then samples, then a release. Returns the final phase. */
static gest_phase_t stroke(gest_t *g, int32_t x0, int32_t y0,
                           int32_t dx, int32_t dy, int steps, int ms_step,
                           bool excluded)
{
    uint32_t t = 1000;
    gest_feed(g, x0, y0, true, t, excluded);
    for (int i = 1; i <= steps; i++) {
        t += (uint32_t) ms_step;
        gest_feed(g, x0 + dx * i / steps, y0 + dy * i / steps, true, t, false);
    }
    t += (uint32_t) ms_step;
    return gest_feed(g, x0 + dx, y0 + dy, false, t, false);
}

static void a_tap_is_never_taken(void)
{
    gest_t g;
    gest_init(&g, &BENCH);

    /* The property the whole design rests on: a press and release inside a
     * strip, with no movement, is invisible. The app underneath gets its tap
     * and nothing here ever asked for the pointer. */
    ok(gest_feed(&g, 4, 120, true, 1000, false) == GEST_PHASE_WATCH,
       "a press in the strip is watched");
    ok(gest_feed(&g, 4, 120, false, 1080, false) == GEST_PHASE_IDLE,
       "and releasing without moving comes to nothing");
    ok(gest_action(&g) == GEST_NONE, "no action");

    /* A press that wanders a couple of pixels - which every real finger does -
     * is still a tap. */
    gest_init(&g, &BENCH);
    ok(stroke(&g, 4, 120, 3, 2, 3, 20, false) == GEST_PHASE_IDLE,
       "3 px of wander is a tap, not a swipe");

    /* And a tap in the middle of the panel is not even watched. */
    gest_init(&g, &BENCH);
    ok(gest_feed(&g, 160, 120, true, 1000, false) == GEST_PHASE_IDLE,
       "a press away from any edge is idle from the first sample");
}

static void claiming(void)
{
    gest_t g;

    /* 26 px inward is the claim. One short is not. */
    gest_init(&g, &BENCH);
    gest_feed(&g, 2, 120, true, 1000, false);
    ok(gest_feed(&g, 2 + 25, 120, true, 1040, false) == GEST_PHASE_WATCH,
       "25 px in is still the app's stroke");
    ok(gest_feed(&g, 2 + 26, 120, true, 1060, false) == GEST_PHASE_DRAG,
       "26 px in claims it");

    /* The time window. A finger that sits still for a third of a second and
     * then drags is dragging a control, not swiping in from the bezel. */
    gest_init(&g, &BENCH);
    gest_feed(&g, 2, 120, true, 1000, false);
    ok(gest_feed(&g, 2, 120, true, 1301, false) == GEST_PHASE_IDLE,
       "past 300 ms the stroke is given up");
    ok(gest_feed(&g, 2 + 80, 120, true, 1400, false) == GEST_PHASE_IDLE,
       "and it is given up for good - a slow drag is never taken out from "
       "under the app halfway through");

    /* Direction. A stroke that starts in the left strip but is mostly going
     * down is a list being scrolled, and taking it would make every scrollable
     * app unusable near an edge. */
    gest_init(&g, &BENCH);
    gest_feed(&g, 2, 120, true, 1000, false);
    ok(gest_feed(&g, 2 + 30, 120 + 60, true, 1080, false) == GEST_PHASE_WATCH,
       "30 px in and 60 px along is a scroll, not a back gesture");
    gest_init(&g, &BENCH);
    gest_feed(&g, 2, 120, true, 1000, false);
    ok(gest_feed(&g, 2 + 60, 120 + 30, true, 1080, false) == GEST_PHASE_DRAG,
       "60 px in and 30 px along is a back gesture");
}

static void committing(void)
{
    gest_t g;

    /* 79 px is the commit. */
    gest_init(&g, &BENCH);
    ok(stroke(&g, 2, 120, 79, 0, 8, 30, false) == GEST_PHASE_COMMIT,
       "79 px in from the left commits");
    ok(gest_action(&g) == GEST_BACK, "and it is back");

    gest_init(&g, &BENCH);
    ok(stroke(&g, 318, 120, -79, 0, 8, 30, false) == GEST_PHASE_COMMIT,
       "the right edge works the same way");
    ok(gest_action(&g) == GEST_BACK, "and is also back");

    gest_init(&g, &BENCH);
    ok(stroke(&g, 160, 238, 0, -79, 8, 30, false) == GEST_PHASE_COMMIT,
       "up from the bottom");
    ok(gest_action(&g) == GEST_HOME, "is home");

    gest_init(&g, &BENCH);
    ok(stroke(&g, 160, 2, 0, 79, 8, 30, false) == GEST_PHASE_COMMIT,
       "down from the top");
    ok(gest_action(&g) == GEST_SETTINGS, "is settings");
}

static void cancelling(void)
{
    gest_t g;

    /* Far enough to claim, not far enough to commit, and let go slowly. */
    gest_init(&g, &BENCH);
    ok(stroke(&g, 2, 120, 50, 0, 10, 40, false) == GEST_PHASE_CANCEL,
       "50 px, released slowly, is not enough");
    ok(gest_action(&g) == GEST_NONE, "and nothing happens");

    /* Out past the commit threshold and then back to the edge. This is how a
     * person says no after they have seen the overlay, and it has to win. */
    gest_init(&g, &BENCH);
    uint32_t t = 1000;
    gest_feed(&g, 2, 120, true, t, false);
    for (int x = 10; x <= 100; x += 10) { t += 20; gest_feed(&g, 2 + x, 120, true, t, false); }
    ok(gest_will_commit(&g), "at 100 px the overlay says it will commit");
    for (int x = 90; x >= 10; x -= 10) { t += 20; gest_feed(&g, 2 + x, 120, true, t, false); }
    ok(!gest_will_commit(&g), "dragged back, it says it will not");
    t += 20;
    ok(gest_feed(&g, 2 + 10, 120, false, t, false) == GEST_PHASE_CANCEL,
       "and releasing there cancels, however far out it went");
}

static void flinging(void)
{
    gest_t g;

    /* Past 6 mm (39 px) and still moving faster than 197 px/s. 60 px in with
     * the last 20 ms covering 10 px is 500 px/s. */
    gest_init(&g, &BENCH);
    uint32_t t = 1000;
    gest_feed(&g, 2, 120, true, t, false);
    t += 20; gest_feed(&g, 2 + 30, 120, true, t, false);
    t += 20; gest_feed(&g, 2 + 50, 120, true, t, false);
    t += 20; gest_feed(&g, 2 + 60, 120, true, t, false);
    t += 20;
    ok(gest_feed(&g, 2 + 70, 120, false, t, false) == GEST_PHASE_COMMIT,
       "60 px and still moving at 500 px/s is a fling, and commits short");

    /* The same distance, arrived at slowly and stopped, does not. */
    gest_init(&g, &BENCH);
    t = 1000;
    gest_feed(&g, 2, 120, true, t, false);
    for (int x = 10; x <= 70; x += 10) { t += 60; gest_feed(&g, 2 + x, 120, true, t, false); }
    t += 60;
    ok(gest_feed(&g, 2 + 70, 120, false, t, false) == GEST_PHASE_CANCEL,
       "the same 70 px, crawled and stopped, does not");

    /* The floor, which is the half of the fling rule that is easy to leave
     * out and impossible to notice missing until the panel is on a wall. A
     * very short, very fast twitch out of the strip is moving far quicker than
     * the fling threshold and must still come to nothing - otherwise every
     * brush against the bezel is a back. */
    gest_init(&g, &BENCH);
    t = 1000;
    gest_feed(&g, 2, 120, true, t, false);
    t += 10;
    ok(gest_feed(&g, 2 + 27, 120, true, t, false) == GEST_PHASE_DRAG,
       "27 px in 10 ms claims the stroke");
    t += 15;
    ok(gest_feed(&g, 2 + 35, 120, false, t, false) == GEST_PHASE_CANCEL,
       "but releasing at 35 px - under the 39 px floor - does nothing, even "
       "though the finger was moving at 1400 px/s when it left");

    /* A fling that ends back inside the floor is still a cancel:
     * pulling it back means no, and no beats fast. */
    gest_init(&g, &BENCH);
    t = 1000;
    gest_feed(&g, 2, 120, true, t, false);
    t += 20; gest_feed(&g, 2 + 60, 120, true, t, false);
    t += 20; gest_feed(&g, 2 + 30, 120, true, t, false);
    t += 20;
    ok(gest_feed(&g, 2 + 10, 120, false, t, false) == GEST_PHASE_CANCEL,
       "a fast flick back to the edge cancels rather than committing");
}

static void exclusion_is_bounded(void)
{
    gest_t g;

    /* An app with a slider against the left edge may have the stroke. */
    gest_init(&g, &BENCH);
    ok(stroke(&g, 2, 120, 100, 0, 10, 20, true) == GEST_PHASE_IDLE,
       "a node that claimed the left edge keeps its drag");

    gest_init(&g, &BENCH);
    ok(stroke(&g, 318, 120, -100, 0, 10, 20, true) == GEST_PHASE_IDLE,
       "and the right edge");

    /* It may not have the ones that are the way out. This is the bound, and it
     * is the difference between an app that is inconvenient and an app that
     * can trap somebody in front of a wall panel. */
    gest_init(&g, &BENCH);
    ok(stroke(&g, 160, 238, 0, -100, 10, 20, true) == GEST_PHASE_COMMIT,
       "an app may not take the bottom edge - home still fires");
    ok(gest_action(&g) == GEST_HOME, "and it is still home");

    gest_init(&g, &BENCH);
    ok(stroke(&g, 160, 2, 0, 100, 10, 20, true) == GEST_PHASE_COMMIT,
       "nor the top edge - settings still fires");
    ok(gest_action(&g) == GEST_SETTINGS, "and it is still settings");
}

static void progress_for_the_overlay(void)
{
    gest_t g;
    gest_init(&g, &BENCH);
    ok(gest_progress(&g) == 0, "nothing in progress reads zero");

    gest_feed(&g, 2, 120, true, 1000, false);
    gest_feed(&g, 2 + 40, 120, true, 1040, false);
    int p = gest_progress(&g);
    ok(p > 480 && p < 530, "40 px of a 79 px commit is about half way");

    gest_feed(&g, 2 + 79, 120, true, 1080, false);
    ok(gest_progress(&g) == 1000, "at the threshold it is full");
    ok(gest_will_commit(&g), "and the overlay changes colour");

    gest_feed(&g, 2 + 200, 120, true, 1120, false);
    ok(gest_progress(&g) == 1000,
       "and it saturates - past the threshold there is nothing further to say");
}

/* The bottom strip is not shared with the scroll recogniser. @req UI-5
 *
 * lumilang.c claims a stroke as a scroll at 2 mm and this file claims one as a
 * gesture at 4, so on a screen with a list at the bottom the scroll would win
 * on the numbers and the panel's only guaranteed way home would be swallowed.
 * The rule that settles it is that movement beginning in the bottom strip
 * never scrolls, and this is where that rule is a test rather than a comment.
 *
 * The boundary is stated in pixels worked out by hand, like every other number
 * in this file - 4 mm is 26 px at 167 dpi, so the strip is rows 214..239 of a
 * 240 px panel. The last two cases are the ones that matter if somebody
 * retunes GEST_STRIP_MM: they read g.strip_px and assert the rule tracks the
 * strip the recogniser actually uses, on a panel whose strip is a different
 * number of pixels entirely.
 */
static void the_bottom_strip_never_scrolls(void)
{
    gest_t g;
    gest_init(&g, &BENCH);

    ok(!gest_scroll_allowed(&g, 160, 239), "the last row does not scroll");
    ok(!gest_scroll_allowed(&g, 160, 214), "nor does the top row of the strip");
    ok(gest_scroll_allowed(&g, 160, 213),
       "one pixel above it scrolls normally");
    ok(gest_scroll_allowed(&g, 160, 120),
       "and the middle of the panel was never in question");

    /* Only the bottom. Back has an on-screen equivalent that rule 18 already
     * requires, and settings is not an app's escape from anything, so neither
     * costs a stroke that starts there. */
    ok(gest_scroll_allowed(&g, 2, 120), "the left strip still scrolls");
    ok(gest_scroll_allowed(&g, 317, 120), "so does the right");
    ok(gest_scroll_allowed(&g, 160, 2), "and so does the top");

    /* Off the glass is nobody's strip. */
    ok(gest_scroll_allowed(&g, 160, 240), "a point off the bottom is not it");

    /* A round panel's strips are sectors of the annulus, not rectangles, and
     * the rule follows those rather than a rectangle of its own: the point
     * below the centre is in the bottom sector, the one beside it is not. */
    gest_t r;
    gest_init(&r, &ROUND);
    ok(!gest_scroll_allowed(&r, 120, 236), "the round panel's bottom sector");
    ok(gest_scroll_allowed(&r, 4, 120), "and not its left one");

    /* And it moves with the strip rather than with a 4 written here. If
     * GEST_STRIP_MM changes, these two follow it and the hand-worked pixels
     * above fail - which is the pair of failures that says the number moved
     * rather than the rule breaking. */
    ok(!gest_scroll_allowed(&g, 160, 240 - g.strip_px),
       "the first row of the strip, wherever the strip starts");
    ok(gest_scroll_allowed(&g, 160, 240 - g.strip_px - 1),
       "and the row above it, wherever that is");
}

/* ------------------------------------------ the display timeout, and waking
 *
 * @req UI-13
 *
 * The timers first, and then the rule they exist for: a touch that wakes the
 * panel is consumed entirely. These panels drive a real television and real
 * speakers, so a brush past a sleeping one that turns the television on is
 * not a cosmetic bug - and it is invisible in an emulator, because on a panel
 * that is awake by the time anybody looks at it the wrong implementation and
 * the right one are the same screenshot.
 *
 * The numbers are milliseconds and are written out here rather than taken
 * from panel_config.c's defaults, for the reason the top of this file gives:
 * a test that reads its expectations out of the code proves that C is
 * deterministic.
 */

/* The wiring, in four lines. panel_gesture.c's read callback asks the gate
 * first and feeds the recogniser only what the gate delivers, so that is what
 * this asks too - a test that fed gest_feed() directly would be testing a
 * panel nobody built, and the whole point of the rule is that the recogniser
 * never sees a swallowed stroke at all. Returns whether the sample was
 * delivered. */
static bool sample(wake_t *w, gest_t *g, int32_t x, int32_t y, bool pressed,
                   uint32_t ms)
{
    if (!wake_input(w, pressed, ms)) {
        return false;
    }
    gest_feed(g, x, y, pressed, ms, false);
    return true;
}

static void the_timers(void)
{
    wake_t w;
    wake_init(&w, 60000, 180000, 0);

    ok(wake_tick(&w, 0) == PANEL_PRESENT_ACTIVE, "a panel just touched is on");
    ok(wake_tick(&w, 59999) == PANEL_PRESENT_ACTIVE,
       "and is still on a millisecond before it dims");
    ok(wake_tick(&w, 60000) == PANEL_PRESENT_DIM, "a minute alone and it dims");
    ok(wake_tick(&w, 179999) == PANEL_PRESENT_DIM, "and stays dim until off");
    ok(wake_tick(&w, 180000) == PANEL_PRESENT_OFF, "three minutes and it is off");
    ok(wake_tick(&w, 900000) == PANEL_PRESENT_OFF, "and stays off");

    /* Three states and not two, which is the whole of #50's first half: a
     * panel that went straight from on to off would have no warning in it. */
    wake_t d;
    wake_init(&d, 0, 180000, 0);
    ok(wake_tick(&d, 60000) == PANEL_PRESENT_ACTIVE,
       "dim 0 means a panel that never dims");
    ok(wake_tick(&d, 180000) == PANEL_PRESENT_OFF, "and still goes off");

    /* An always-on panel is a legitimate answer - a picture frame wants it -
     * so 0 is never rather than immediately. */
    wake_t always;
    wake_init(&always, 0, 0, 0);
    ok(wake_tick(&always, 86400000u) == PANEL_PRESENT_ACTIVE,
       "off 0 means a panel that is never off, a day later");

    /* The clock wraps every 49 days and a panel is meant to run for years. */
    wake_t late;
    wake_init(&late, 60000, 180000, 0xFFFFF000u);
    ok(wake_tick(&late, 0xFFFFF000u + 180000u) == PANEL_PRESENT_OFF,
       "and the timers survive the millisecond clock wrapping");
}

static void a_finger_holds_the_panel_awake(void)
{
    gest_t g;
    wake_t w;
    gest_init(&g, &BENCH);
    wake_init(&w, 60000, 180000, 0);

    /* Somebody holding a button down is somebody at the panel. A panel that
     * went dark under a long press would be measuring the wrong thing. */
    sample(&w, &g, 160, 120, true, 1000);
    ok(wake_tick(&w, 200000) == PANEL_PRESENT_ACTIVE,
       "nothing times out while a finger is on the glass");
    sample(&w, &g, 160, 120, false, 200000);
    ok(wake_tick(&w, 380000) == PANEL_PRESENT_OFF,
       "and the timeout runs from the moment it lifts");
}

static void a_dim_panel_still_takes_a_touch(void)
{
    gest_t g;
    wake_t w;
    gest_init(&g, &BENCH);
    wake_init(&w, 60000, 180000, 0);

    ok(wake_tick(&w, 60000) == PANEL_PRESENT_DIM, "dim");
    /* Legible, so a person aiming at something is aiming at it. And on a
     * board that cannot dim - which is half the fleet until a board can say
     * whether it dims at all - a dim panel looks exactly like an active one,
     * so swallowing this touch would cost every press a second press for a
     * reason nobody could see. */
    ok(sample(&w, &g, 160, 120, true, 60000),
       "a touch on a dim panel is delivered, not eaten");
    ok(wake_state(&w) == PANEL_PRESENT_ACTIVE, "and brings the panel back");
    ok(sample(&w, &g, 160, 120, false, 60100), "and so is letting go of it");
}

static void waking_consumes_the_whole_gesture(void)
{
    gest_t g;
    wake_t w;
    gest_init(&g, &BENCH);
    wake_init(&w, 60000, 180000, 0);
    ok(wake_tick(&w, 180000) == PANEL_PRESENT_OFF, "the panel is off");

    /* The press. */
    ok(!sample(&w, &g, 160, 120, true, 180000),
       "the touch that wakes the panel is not delivered");
    ok(wake_state(&w) == PANEL_PRESENT_ACTIVE, "but it does wake it");
    ok(wake_eating(&w), "and the panel says it is eating this stroke");

    /* The release, which is the half a naive implementation drops. Swallow
     * only the press and the release still lands, so a button fires on lift -
     * on a panel whose buttons switch a television on. */
    ok(!sample(&w, &g, 160, 120, false, 180200),
       "and neither is letting go of it, or a button fires on lift");
    ok(!wake_eating(&w), "the stroke ends with the finger");

    /* The next fresh touch is the first one the panel acts on. */
    ok(sample(&w, &g, 160, 120, true, 181000),
       "the touch after the waking one is delivered normally");
    ok(sample(&w, &g, 160, 120, false, 181200), "and so is its release");
}

static void a_drag_that_wakes_is_not_a_gesture(void)
{
    gest_t g;
    wake_t w;
    gest_init(&g, &BENCH);
    wake_init(&w, 60000, 180000, 0);
    wake_tick(&w, 180000);

    /* Up from the bottom edge, far enough and fast enough to be home twice
     * over: 100 px against a 79 px commit. Waking with a sideways brush
     * navigating is the second wrong implementation - swallow the press and
     * the release and a *drag* still becomes a swipe. */
    uint32_t t = 180000;
    bool any = false;
    any |= sample(&w, &g, 160, 239, true, t);
    for (int32_t dy = 10; dy <= 100; dy += 10) {
        t += 10;
        any |= sample(&w, &g, 160, 239 - dy, true, t);
    }
    any |= sample(&w, &g, 160, 139, false, t + 10);

    ok(!any, "not one sample of a stroke that wakes the panel is delivered");
    ok(g.phase == GEST_PHASE_IDLE,
       "so the recogniser never saw it - it is not fed and then discarded, "
       "or the edge detectors keep half a stroke");
    ok(gest_action(&g) == GEST_NONE, "and no gesture comes out of it: no back, "
       "no home, no scroll");
    ok(!g.down, "the recogniser does not even think a finger is down");

    /* The same stroke on a panel that is awake is home, which is what says
     * the assertions above are about the gate and not about the stroke. */
    t += 1000;
    sample(&w, &g, 160, 239, true, t);
    for (int32_t dy = 10; dy <= 100; dy += 10) {
        t += 10;
        sample(&w, &g, 160, 239 - dy, true, t);
    }
    sample(&w, &g, 160, 139, false, t + 10);
    ok(gest_action(&g) == GEST_HOME,
       "and the very same stroke on a woken panel is home");
}

/* One spelling of each state, shared by the log, the @@PRESENT marker, the
 * step record and a scenario's `display:` expectation. Pinned here because
 * three files agreeing by accident is three files that stop agreeing. */
static void the_states_are_spelled_one_way(void)
{
    ok(!strcmp(wake_present_name(PANEL_PRESENT_ACTIVE), "active"), "active");
    ok(!strcmp(wake_present_name(PANEL_PRESENT_DIM), "dim"), "dim");
    ok(!strcmp(wake_present_name(PANEL_PRESENT_OFF), "off"), "off");
}

int main(void)
{
    thresholds();
    edges();
    round_sectors();
    a_tap_is_never_taken();
    claiming();
    committing();
    cancelling();
    flinging();
    exclusion_is_bounded();
    the_bottom_strip_never_scrolls();
    progress_for_the_overlay();
    the_timers();
    a_finger_holds_the_panel_awake();
    a_dim_panel_still_takes_a_touch();
    waking_consumes_the_whole_gesture();
    a_drag_that_wakes_is_not_a_gesture();
    the_states_are_spelled_one_way();
    printf("system gestures: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
