/* @req UI-3 @req PLG-20
 *
 * What the system gestures do to a stroke, asked on a host in a millisecond: thresholds, corners and flings are
 * invisible in a screenshot and visible here.
 *
 *     cc -Wall -Wextra -Werror -o test_gesture test_gesture.c ../main/gesture.c -I../main \
 *        -I../../lumilang/engine -I../../lumilang/include
 *
 * Expected pixels are worked out by hand from gesture.h's millimetres, never from its constants, so a retuned
 * threshold fails here and is changed here, in the open.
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
/* The 1.28" round panel: 240x240 at 188 dpi. */
static const gest_panel_t ROUND = { .w = 240, .h = 240, .dpi = 188, .round = true };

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
    ok(r.commit_px == 89, "12 mm is 89 px at 188 dpi - the same gesture, "
       "more pixels");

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

/* A commit named by the finger's travel; the top and a cancel name none. @req UI-53 */
static void swipe_is(int32_t x, int32_t y, int32_t dx, int32_t dy, int ms,
                     const char *want)
{
    gest_t s;
    gest_init(&s, &BENCH);
    stroke(&s, x, y, dx, dy, 8, ms, false);
    const char *got = gest_swipe_dir(&s);
    ok(want ? got && !strcmp(got, want) : !got,
       "a commit names the finger's travel; the top and a cancel name none");
}

static void swipe_names(void)
{
    swipe_is(2, 120, 79, 0, 30, "right");
    swipe_is(318, 120, -79, 0, 30, "left");
    swipe_is(160, 238, 0, -79, 30, "up");
    swipe_is(160, 2, 0, 79, 30, NULL);
    swipe_is(2, 120, 50, 0, 40, NULL);
}

/* A fling names its swipe once: the commit is one sample, every later release
 * sample and a bounce that re-presses mid-glass name none. @req UI-53 */
static void a_fling_names_one_swipe(void)
{
    gest_t g;
    gest_init(&g, &BENCH);
    uint32_t t = 1000;
    int named = 0;
    const int32_t xs[] = { 318, 288, 268, 258 };
    for (unsigned i = 0; i < sizeof xs / sizeof *xs; i++, t += 20) {
        gest_feed(&g, xs[i], 120, true, t, false);
        named += gest_swipe_dir(&g) != NULL;
    }
    gest_feed(&g, 248, 120, false, t, false);
    named += gest_swipe_dir(&g) != NULL;
    for (int i = 0; i < 3; i++) { t += 5; gest_feed(&g, 248, 120, false, t, false); named += gest_swipe_dir(&g) != NULL; }
    t += 5; gest_feed(&g, 240, 120, true, t, false);   /* the controller's bounce */
    for (int x = 230; x >= 150; x -= 20) { t += 20; gest_feed(&g, x, 120, true, t, false); named += gest_swipe_dir(&g) != NULL; }
    t += 20; gest_feed(&g, 140, 120, false, t, false);
    named += gest_swipe_dir(&g) != NULL;
    ok(named == 1, "a fling, its trailing release samples and a bounce name one swipe");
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

/* ------------------------------------------------------------- the sampling
 *
 * What reaches the recogniser, rather than what it does with it. Everything
 * above this point tests the state machine given its inputs, and the state
 * machine was correct while the panel felt broken - because the inputs were
 * wrong. These are the checks that would have caught that.
 */

/* Replay a straight stroke at a stated sample period and return the verdict.
 * `rel_carries_new` says whether the release sample carries a coordinate the
 * previous read had not already seen, which is a property of the touch driver
 * and not of the finger - and which the old velocity measure depended on
 * entirely. */
static gest_phase_t replay(gest_t *g, const gest_panel_t *p,
                           int x0, int y0, int x1, int y1,
                           int dur_ms, int period_ms, int rel_carries_new)
{
    gest_init(g, p);
    uint32_t t0 = 1000;
    int e = 0;
    for (;; e += period_ms) {
        if (e > dur_ms) e = dur_ms;
        int x = x0 + (x1 - x0) * e / (dur_ms ? dur_ms : 1);
        int y = y0 + (y1 - y0) * e / (dur_ms ? dur_ms : 1);
        gest_feed(g, x, y, true, t0 + e, 0);
        if (e >= dur_ms) break;
    }
    /* The release arrives one period after the last read. It carries either
     * the finger's true end point or the coordinate the last read already
     * had, per the flag. */
    int lx = rel_carries_new ? x1 : x0 + (x1 - x0) * e / (dur_ms ? dur_ms : 1);
    int ly = rel_carries_new ? y1 : y0 + (y1 - y0) * e / (dur_ms ? dur_ms : 1);
    return gest_feed(g, lx, ly, false, t0 + dur_ms + period_ms, 0);
}

/* The number that decides whether any of the thresholds above can be met.
 *
 * A recogniser is fed by a timer, so the press sample is the origin plus
 * however far the finger moved before anything looked. If that displacement
 * can exceed the strip, the gesture does not fail *sometimes* - it fails on
 * whichever strokes happen to fall the wrong side of the sample clock, which
 * is what "sloppy and not properly detected" sounds like from the outside. */
static void the_press_sample_is_not_the_finger(void)
{
    gest_t g;
    gest_init(&g, &BENCH);

    /* The bound gesture.h derives GEST_SAMPLE_MS from, restated here in the
     * units it was derived in rather than recomputed from the constant. A
     * brisk edge swipe is 200 mm/s; the strip is GEST_STRIP_MM. */
    ok(200.0 * GEST_SAMPLE_MS / 1000.0 <= GEST_STRIP_MM,
       "a finger at 200 mm/s cannot cross the strip between two samples");
    /* And the figure LVGL would have used if nothing set the period, which is
     * the configuration this panel actually shipped with. It fails the same
     * bound by 65%, which is the whole bug. */
    ok(200.0 * 33 / 1000.0 > GEST_STRIP_MM,
       "at LVGL's default 33 ms it crosses it, which is why the period is set");

    /* The same arithmetic as pixels on the bench panel. 167 dpi is 6.57 px/mm,
     * so 200 mm/s is 1314 px/s. */
    int lost_at_33 = 1314 * 33 / 1000;          /* 43 px */
    int lost_at_10 = 1314 * GEST_SAMPLE_MS / 1000; /* 13 px */
    ok(gest_edge_at(&g, lost_at_33, 120) == GEST_EDGE_NONE,
       "43 px in - one 33 ms sample of a brisk swipe - is already past the "
       "26 px strip, so the press sample lands outside it and nothing begins");
    ok(gest_edge_at(&g, lost_at_10, 120) == GEST_EDGE_LEFT,
       "13 px in - one GEST_SAMPLE_MS sample - is still inside it");

    /* A fast flick is 400 mm/s and spends the whole strip in one sample even
     * at GEST_SAMPLE_MS. That is a stated limit rather than a hidden one: the
     * strip cannot be narrower than one sample of the fastest stroke, and
     * this is the check that fails if either number is changed alone. */
    ok(400.0 * GEST_SAMPLE_MS / 1000.0 <= GEST_STRIP_MM,
       "and a 400 mm/s flick spends exactly the strip, which is the limit");
}

/* The velocity, which decides every stroke between the 6 mm floor and the
 * 12 mm commit - the short flick, and the only stroke whose outcome the fling
 * test can change. */
static void the_fling_is_measured_over_a_window(void)
{
    gest_t g;
    uint32_t t;

    /* The case that was broken and could not be seen from inside the state
     * machine: a real flick whose release sample carries the coordinate the
     * previous read already had. Almost every touch driver does this - it
     * reports no contact and leaves the last point in place - and the old
     * measure read it as a dead stop, because its reference sample had been
     * advanced to that same last point. */
    gest_init(&g, &BENCH);
    t = 1000;
    gest_feed(&g, 2, 120, true, t, 0);
    for (int i = 1; i <= 6; i++) {
        t += GEST_SAMPLE_MS;
        gest_feed(&g, 2 + 10 * i, 120, true, t, 0);
    }
    t += GEST_SAMPLE_MS;
    ok(gest_feed(&g, 2 + 60, 120, false, t, 0) == GEST_PHASE_COMMIT,
       "a 60 px flick still commits when the release carries no new "
       "coordinate - which is what a touch driver reports on lift");
    ok(g.last_speed_ms >= GEST_VEL_MS,
       "and the speed was measured over the whole window, not over the gap "
       "to the sample before it");
    ok(g.last_speed > 700 && g.last_speed < 900,
       "50 px over 60 ms is 833 px/s");

    /* The same stroke, but the finger genuinely stopped and rested before
     * lifting. A window long enough to see the throw is also long enough to
     * see the stop, which is the property that makes it a measurement. */
    gest_init(&g, &BENCH);
    t = 1000;
    gest_feed(&g, 2, 120, true, t, 0);
    for (int i = 1; i <= 6; i++) {
        t += GEST_SAMPLE_MS;
        gest_feed(&g, 2 + 10 * i, 120, true, t, 0);
    }
    for (int i = 0; i < 8; i++) {          /* held still for 80 ms */
        t += GEST_SAMPLE_MS;
        gest_feed(&g, 2 + 60, 120, true, t, 0);
    }
    t += GEST_SAMPLE_MS;
    ok(gest_feed(&g, 2 + 60, 120, false, t, 0) == GEST_PHASE_CANCEL,
       "the same 60 px, held still for 80 ms and then lifted, is not a fling");
    ok(g.last_speed == 0, "a finger that has stopped reads zero");

    /* The window has to survive a sample period it was not written for. At
     * 33 ms the history spans the window in three samples instead of six and
     * the answer is still a speed rather than a one-sample difference - the
     * property the old 20 ms constant did not have at any period at all. */
    gest_t s;
    replay(&s, &BENCH, 2, 120, 2 + 66, 120, 66, 33, 0);
    ok(s.last_speed_ms >= 33,
       "at a 33 ms sample period the window is still more than one sample");
}

/* The same physical stroke, sampled at different rates, has to reach the same
 * verdict - or the panel's behaviour is a property of a timer rather than of
 * what somebody did with their hand. */
static void one_stroke_one_verdict(void)
{
    gest_t g;
    /* A brisk 12.5 mm back swipe: 82 px in 60 ms on the bench panel. Past the
     * 79 px commit, so this one is decided on distance and every rate must
     * agree. */
    ok(replay(&g, &BENCH, 3, 120, 85, 120, 60, GEST_SAMPLE_MS, 1) == GEST_PHASE_COMMIT,
       "a 12.5 mm swipe commits at GEST_SAMPLE_MS");
    ok(replay(&g, &BENCH, 3, 120, 85, 120, 60, 20, 1) == GEST_PHASE_COMMIT,
       "and at 20 ms");
    ok(replay(&g, &BENCH, 3, 120, 85, 120, 60, 33, 1) == GEST_PHASE_COMMIT,
       "and at 33 ms - distance does not care how often it was sampled");

    /* And the short flick, which is decided on speed. This is the one that
     * used to change its mind with the sample period: it committed at 10 and
     * 20 ms and cancelled at 33 and 50, on the same hand movement. */
    ok(replay(&g, &BENCH, 3, 120, 55, 120, 30, GEST_SAMPLE_MS, 1) == GEST_PHASE_COMMIT,
       "an 8 mm flick at 264 mm/s commits at GEST_SAMPLE_MS");
    ok(replay(&g, &BENCH, 3, 120, 55, 120, 30, 20, 1) == GEST_PHASE_COMMIT,
       "and at 20 ms");

    /* A crawl of the same length must not, at any rate. */
    ok(replay(&g, &BENCH, 3, 120, 55, 120, 400, GEST_SAMPLE_MS, 1) == GEST_PHASE_CANCEL,
       "the same 8 mm crawled over 400 ms does not");
    ok(replay(&g, &BENCH, 3, 120, 55, 120, 400, 33, 1) == GEST_PHASE_CANCEL,
       "at any sample period");
}

/* Where the handle goes and which way it points. The overlay draws it, and
 * two implementations of "which way is inward" is two places for them to
 * disagree - the same argument gest_edge_at() is exposed for. */
static void the_handle_has_a_place_and_a_direction(void)
{
    gest_t g;
    int32_t dx, dy;

    /* Nothing on the glass: no direction, and the caller is told so rather
     * than handed a default that points somewhere. */
    gest_init(&g, &BENCH);
    gest_dir(&g, &dx, &dy);
    ok(dx == 0 && dy == 0, "no stroke has no direction");
    ok(!gest_handle_visible(&g), "and nothing is drawn");

    /* A tap in the strip is invisible, which is the rule the whole design
     * hangs off: the app owns the pointer and nothing may appear over it. */
    gest_init(&g, &BENCH);
    gest_feed(&g, 2, 120, true, 1000, 0);
    ok(!gest_handle_visible(&g), "a press in a strip draws nothing");
    gest_feed(&g, 2, 120, true, 1010, 0);
    ok(!gest_handle_visible(&g), "and still nothing while it has not moved");
    gest_feed(&g, 2, 120, false, 1150, 0);
    ok(!gest_handle_visible(&g), "a tap in a strip is invisible from end to end");

    /* The first sample that moves brings the handle up, before the claim. */
    gest_init(&g, &BENCH);
    gest_feed(&g, 2, 120, true, 1000, 0);
    gest_feed(&g, 6, 120, true, 1010, 0);
    ok(gest_handle_visible(&g), "the first movement brings it up");
    ok(g.phase == GEST_PHASE_WATCH, "before the stroke is claimed");
    ok(g.sx == 2 && g.sy == 120, "at the origin, not under the finger");
    gest_dir(&g, &dx, &dy);
    ok(dx == 1000 && dy == 0, "pointing inward from the left edge");

    /* Each rectangular edge is one of four axis answers. */
    gest_init(&g, &BENCH);
    gest_feed(&g, 317, 120, true, 1000, 0);
    gest_dir(&g, &dx, &dy);
    ok(dx == -1000 && dy == 0, "the right strip points left");
    gest_init(&g, &BENCH);
    gest_feed(&g, 160, 2, true, 1000, 0);
    gest_dir(&g, &dx, &dy);
    ok(dx == 0 && dy == 1000, "the top strip points down");
    gest_init(&g, &BENCH);
    gest_feed(&g, 160, 237, true, 1000, 0);
    gest_dir(&g, &dx, &dy);
    ok(dx == 0 && dy == -1000, "the bottom strip points up");

    /* A round panel's edge is an arc, so inward is the radius and not an
     * axis. At 45 degrees round the rim the two components are equal, which a
     * screen-axis answer could never produce. */
    gest_init(&g, &ROUND);
    gest_feed(&g, 120 - 74, 120 - 74, true, 1000, 0);   /* up-left, r = 105 */
    ok(g.edge == GEST_EDGE_LEFT || g.edge == GEST_EDGE_TOP,
       "a point at 45 degrees is in one of the two sectors it touches");
    gest_dir(&g, &dx, &dy);
    ok(dx > 600 && dx < 780 && dy > 600 && dy < 780,
       "and the handle points along the radius - both components equal, "
       "which is 0.707 of a unit vector");

    /* Straight left on a round panel is the same answer a rectangle gives,
     * which is what says the two geometries agree where they overlap. */
    gest_init(&g, &ROUND);
    gest_feed(&g, 120 - 105, 120, true, 1000, 0);
    gest_dir(&g, &dx, &dy);
    ok(dx == 1000 && dy == 0, "and straight in from the left is still (1, 0)");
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

    /* And the bottom, over its own rectangle (UI-57): a level or an XY pad on
     * the bottom edge keeps its low end, and home stays in the settings sheet. */
    gest_init(&g, &BENCH);
    ok(stroke(&g, 160, 238, 0, -100, 10, 20, true) == GEST_PHASE_IDLE,
       "a node that claimed the bottom edge keeps its drag");

    /* It may not have settings, the way out that is always there. This is the
     * bound, and it is the difference between an app that is inconvenient and
     * an app that can trap somebody in front of a wall panel. */
    gest_init(&g, &BENCH);
    ok(stroke(&g, 160, 238, 0, -100, 10, 20, false) == GEST_PHASE_COMMIT,
       "unclaimed, the bottom edge is home");
    ok(gest_action(&g) == GEST_HOME, "and it is home");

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
 * lumilang.c claims a scroll at 2 mm and this file a gesture at 4, so a list at the bottom would swallow the only sure way
 * home: movement beginning in the bottom strip never scrolls. 4 mm is 26 px at 167 dpi, rows 214..239 of 240; the last
 * cases read the strip the recogniser uses, on a panel whose strip is another width.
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

/* Every 10 ms from `from` to `to`, the key `down` or not; the events, in order, as letters (D, S, L). @req HW-33 */
static void key_run(gkey_t *k, bool down, uint32_t from, uint32_t to, char *log)
{
    static const char NAME[] = " DSL";
    for (uint32_t t = from; t < to; t += 10) {
        gkey_event_t e = gkey_feed(k, down, t);
        if (e != GKEY_NONE) {
            size_t n = strlen(log);
            log[n] = NAME[e];
            log[n + 1] = '\0';
        }
    }
}

static void a_key_is_debounced_armed_and_timed(void)
{
    gkey_t k;
    char log[32] = "";
    gkey_init(&k, 0);
    key_run(&k, true, 0, 2000, log);
    ok(!log[0], "a key held from boot (a strap) fires nothing, not even its release");
    key_run(&k, false, 2000, 2100, log);
    ok(!log[0], "and its release arms it silently");
    key_run(&k, true, 2100, 2120, log);
    key_run(&k, false, 2120, 2200, log);
    ok(!log[0], "a 20 ms blip is a bounce, not a press");
    for (uint32_t t = 2200; t < 2300; t += 5) {
        gkey_feed(&k, (t / 5) & 1, t);
    }
    key_run(&k, false, 2300, 2400, log);
    ok(!log[0], "chatter every 5 ms is never a press");
    key_run(&k, true, 2400, 2550, log);
    key_run(&k, false, 2550, 2650, log);
    ok(!strcmp(log, "DS"), "150 ms down is a press and a short release");
    log[0] = '\0';
    key_run(&k, true, 3000, 3590, log);
    ok(!strcmp(log, "D"), "590 ms down is not yet long");
    key_run(&k, true, 3590, 4500, log);
    ok(!strcmp(log, "DL"), "long fires once at 600 ms, while the key is still down");
    key_run(&k, false, 4500, 4600, log);
    ok(!strcmp(log, "DL"), "and the release after a long fires nothing");

    gkey_init(&k, 0);
    log[0] = '\0';
    key_run(&k, false, 0, 50, log);
    key_run(&k, true, 50, 200, log);
    ok(!strcmp(log, "D"), "a key read released at boot is armed at once");
}

/* @req DEV-18 @req UI-13 */
static void presence_is_reported_with_its_age_and_woken_only_when_off(void)
{
    wake_t idle_timer;
    wake_init(&idle_timer, 60000, 180000, 1000);
    ok(wake_state(&idle_timer) == PANEL_PRESENT_ACTIVE && wake_since_seconds(&idle_timer, 4000) == 3, "active, and for 3 s");
    ok(!wake_remote(&idle_timer, 5000) && wake_since_seconds(&idle_timer, 5000) == 4, "WAKE on an active panel does nothing");
    ok(wake_tick(&idle_timer, 70000) == PANEL_PRESENT_DIM, "dim after a minute");
    ok(wake_since_seconds(&idle_timer, 72000) == 2, "the age restarts at the change");
    ok(!wake_remote(&idle_timer, 72000) && wake_state(&idle_timer) == PANEL_PRESENT_DIM, "WAKE on a dim panel does nothing");
    ok(wake_tick(&idle_timer, 190000) == PANEL_PRESENT_OFF, "off");
    ok(wake_tick(&idle_timer, 250000) == PANEL_PRESENT_OFF && wake_since_seconds(&idle_timer, 250000) == 60, "and the age keeps counting");
    ok(wake_remote(&idle_timer, 250000), "WAKE on an off panel wakes it");
    ok(wake_state(&idle_timer) == PANEL_PRESENT_ACTIVE && wake_since_seconds(&idle_timer, 251000) == 1 && !wake_eating(&idle_timer),
       "active again, its age restarted, no touch being eaten");
    ok(wake_tick(&idle_timer, 251000) == PANEL_PRESENT_ACTIVE, "and the timer restarted");
    wake_init(&idle_timer, 0, 0, 0xFFFFF000u);
    ok(wake_since_seconds(&idle_timer, 0xFFFFF000u + 5000u) == 5, "the age is right across the 49-day wrap");
}

/* @req UI-13: the server's DISPLAY verb. */
static void the_server_sets_and_holds_the_display(void)
{
    wake_t w;
    wake_init(&w, 60000, 180000, 0);
    wake_set_timers(&w, 10000, 20000);
    ok(wake_tick(&w, 11000) == PANEL_PRESENT_DIM && wake_tick(&w, 21000) == PANEL_PRESENT_OFF, "new timers count at once");
    ok(wake_light(&w, 30000, 22000) && wake_state(&w) == PANEL_PRESENT_ACTIVE && !wake_eating(&w),
       "ON wakes an off panel, no touch eaten");
    ok(wake_tick(&w, 51000) == PANEL_PRESENT_ACTIVE && wake_held_ms(&w, 51000) == 1000, "held: no dim, no off for 30 s");
    ok(wake_light(&w, 30000, 51000) && wake_tick(&w, 80000) == PANEL_PRESENT_ACTIVE, "a renewal before the end extends it");
    ok(wake_tick(&w, 80999) == PANEL_PRESENT_ACTIVE && wake_held_ms(&w, 80999) == 1, "held to its last ms");
    ok(wake_tick(&w, 90999) == PANEL_PRESENT_ACTIVE && wake_held_ms(&w, 90999) == 0, "the hold ended at 81 s");
    ok(wake_tick(&w, 91000) == PANEL_PRESENT_DIM && wake_tick(&w, 101000) == PANEL_PRESENT_OFF,
       "then the timers count from the end of the hold, not from the last tick");
    wake_init(&w, 10000, 20000, 0);
    ok(wake_light(&w, 30000, 0) && wake_tick(&w, 31000) == PANEL_PRESENT_ACTIVE,
       "a sparse tick after the hold still counts from its end");
    wake_init(&w, 0, 0, 0xFFFFF000u);
    ok(wake_light(&w, 10000, 0xFFFFF000u) && wake_held_ms(&w, 0xFFFFF000u + 4000u) == 6000, "the hold is right across the wrap");
}

/* @req UI-13: DISPLAY OFF, and what wakes the panel from it. */
static void the_server_darkens_the_display_until_a_wake_source(void)
{
    wake_t w;
    wake_init(&w, 60000, 180000, 0);
    ok(wake_tick(&w, 70000) == PANEL_PRESENT_DIM && wake_light(&w, 0, 70000) && wake_state(&w) == PANEL_PRESENT_ACTIVE,
       "ON lights a dim panel, which WAKE leaves alone");
    ok(wake_light(&w, 600000, 71000), "a long hold");
    wake_dark(&w, 72000);
    ok(wake_tick(&w, 72000) == PANEL_PRESENT_OFF && wake_held_ms(&w, 72000) == 0, "OFF darkens at once and lets the hold go");
    ok(wake_tick(&w, 72500) == PANEL_PRESENT_OFF, "and it stays off");
    ok(!wake_input(&w, true, 73000) && wake_state(&w) == PANEL_PRESENT_ACTIVE, "a touch wakes it and is eaten");
    wake_input(&w, false, 73100);
    ok(wake_tick(&w, 80000) == PANEL_PRESENT_ACTIVE, "then it counts on its timers again");
    wake_init(&w, 0, 0, 0);
    wake_dark(&w, 1000);
    ok(wake_tick(&w, 900000) == PANEL_PRESENT_OFF, "OFF holds on a panel whose timers are never");
    ok(!wake_key(&w, 900000) && wake_state(&w) == PANEL_PRESENT_ACTIVE, "a key wakes it");
    wake_init(&w, 60000, 180000, 0);
    ok(wake_input(&w, true, 1000), "a finger is down on a lit panel");
    wake_dark(&w, 1100);
    ok(!wake_input(&w, true, 1200) && !wake_input(&w, false, 1300), "OFF under a finger: the rest of its stroke is eaten");
    ok(wake_state(&w) == PANEL_PRESENT_OFF && wake_input(&w, true, 2000) == false, "the next touch wakes it, eaten");
    wake_input(&w, false, 2100);
}

static void a_key_wakes_the_panel_and_does_nothing_else(void)
{
    wake_t w;
    wake_init(&w, 60000, 180000, 0);
    ok(wake_key(&w, 1000), "a key on an active panel is delivered");
    ok(wake_tick(&w, 60500) == PANEL_PRESENT_ACTIVE, "and counts as somebody at the panel");
    ok(wake_tick(&w, 182000) == PANEL_PRESENT_OFF, "the panel is off");
    ok(!wake_key(&w, 182000), "the key that wakes it is not delivered");
    ok(wake_state(&w) == PANEL_PRESENT_ACTIVE, "but it does wake it");
}

/* The page drag (UI-98), on the 3.5" bench glass: 480x320 at 165 dpi, so
 * 4 mm is 26 px, 6 mm 39 px, 30 mm/s 195 px/s and a quarter of the width 120
 * px. The same strokes are lumilang-ha's frontend/test/gesture.test.ts. */
static gest_phase_t pan_stroke(const int (*pts)[3], int n, bool owned, gest_pan_t *out)
{
    gest_panel_t panel = { .w = 480, .h = 320, .dpi = 165, .round = false };
    gest_pan_t p;
    gest_pan_init(&p, &panel);
    gest_pan_feed(&p, pts[0][0], pts[0][1], true, (uint32_t) pts[0][2], owned);
    for (int i = 1; i < n - 1; i++) {
        gest_pan_feed(&p, pts[i][0], pts[i][1], true, (uint32_t) pts[i][2], false);
    }
    gest_phase_t ph = gest_pan_feed(&p, pts[n - 1][0], pts[n - 1][1], false, (uint32_t) pts[n - 1][2], false);
    if (out) {
        *out = p;
    }
    return ph;
}

static void the_page_drag(void)
{
    gest_panel_t panel = { .w = 480, .h = 320, .dpi = 165, .round = false };
    gest_pan_t p;
    gest_pan_init(&p, &panel);
    ok(p.claim_px == 26 && p.cancel_px == 39 && p.fling_px_s == 195 && p.turn_px == 120, "page drag thresholds at 165 dpi");

    gest_pan_feed(&p, 300, 160, true, 0, false);
    ok(gest_pan_feed(&p, 285, 160, true, 30, false) == GEST_PHASE_WATCH, "15 px is not yet a page drag");
    ok(gest_pan_feed(&p, 270, 161, true, 60, false) == GEST_PHASE_DRAG && p.dx == -30, "30 px sideways is, and the screen follows it");

    static const int next[][3] = { {300, 160, 0}, {270, 160, 50}, {200, 160, 400}, {170, 160, 900} };
    static const int prev[][3] = { {100, 160, 0}, {130, 160, 50}, {200, 160, 400}, {230, 160, 900} };
    gest_pan_t r;
    pan_stroke(next, 4, false, &r);
    ok(gest_pan_step(&r) == 1, "a quarter of the width to the left turns to the next page");
    pan_stroke(prev, 4, false, &r);
    ok(gest_pan_step(&r) == -1, "and to the right, the page before");

    static const int short_slow[][3] = { {300, 160, 0}, {270, 160, 50}, {240, 160, 600}, {240, 160, 900} };
    static const int short_thrown[][3] = { {300, 160, 0}, {270, 160, 20}, {255, 160, 40}, {250, 160, 50} };
    ok(pan_stroke(short_slow, 4, false, NULL) == GEST_PHASE_CANCEL, "short and slow springs back");
    ok(pan_stroke(short_thrown, 4, false, NULL) == GEST_PHASE_COMMIT, "short and thrown turns");

    static const int vertical[][3] = { {300, 100, 0}, {302, 140, 50}, {305, 200, 100} };
    static const int slow[][3] = { {300, 160, 0}, {298, 160, 350}, {200, 160, 500}, {100, 160, 600} };
    static const int owned[][3] = { {300, 160, 0}, {250, 160, 50}, {100, 160, 100} };
    ok(pan_stroke(vertical, 3, false, NULL) == GEST_PHASE_IDLE, "a vertical stroke is the document's");
    ok(pan_stroke(slow, 4, false, NULL) == GEST_PHASE_IDLE, "a press held past the claim window is a control's");
    ok(pan_stroke(owned, 3, true, NULL) == GEST_PHASE_IDLE, "a control or a sideways scroller under the finger keeps its drag");
}

/* @req PWR-9: what any wake source does while the panel is up is wake_source.c's table; presence and motion add no rule here. */
static void a_wake_source_follows_the_action_table(void)
{
    wake_t machine;
    wake_init(&machine, 60000, 180000, 0);
    ok(wake_source_event(&machine, WAKE_CLASS_MOTION, WAKE_ACTION_DISPLAY_ON, 50000) == WAKE_ACTION_IGNORE &&
       wake_tick(&machine, 61000) == PANEL_PRESENT_ACTIVE, "motion at a lit panel is a person there: the dim timer restarts");
    wake_tick(&machine, 400000);
    ok(wake_source_event(&machine, WAKE_CLASS_MOTION, WAKE_ACTION_DISPLAY_ON, 400000) == WAKE_ACTION_DISPLAY_ON &&
       wake_state(&machine) == PANEL_PRESENT_ACTIVE, "motion lights a dark panel, and nothing is consumed");
    wake_tick(&machine, 800000);
    ok(wake_source_event(&machine, WAKE_CLASS_GPIO, WAKE_ACTION_IGNORE, 800000) == WAKE_ACTION_IGNORE &&
       wake_state(&machine) == PANEL_PRESENT_OFF, "a source its board declares to do nothing leaves a dark panel dark");
    ok(wake_source_event(&machine, WAKE_CLASS_TOUCH, WAKE_ACTION_CONSUME_PRESS, 800000) == WAKE_ACTION_CONSUME_PRESS &&
       wake_state(&machine) == PANEL_PRESENT_ACTIVE, "a touch on a dark panel lights it and is consumed");
    ok(wake_source_event(&machine, WAKE_CLASS_CONTROL, WAKE_ACTION_DISPLAY_ON, 800001) == WAKE_ACTION_IGNORE, "and the control channel then wakes nothing");
}

int main(void)
{
    thresholds();
    edges();
    round_sectors();
    a_tap_is_never_taken();
    claiming();
    committing();
    swipe_names();
    a_fling_names_one_swipe();
    cancelling();
    flinging();
    the_press_sample_is_not_the_finger();
    the_fling_is_measured_over_a_window();
    one_stroke_one_verdict();
    the_handle_has_a_place_and_a_direction();
    exclusion_is_bounded();
    the_bottom_strip_never_scrolls();
    progress_for_the_overlay();
    the_timers();
    a_finger_holds_the_panel_awake();
    a_dim_panel_still_takes_a_touch();
    waking_consumes_the_whole_gesture();
    a_drag_that_wakes_is_not_a_gesture();
    the_states_are_spelled_one_way();
    a_key_is_debounced_armed_and_timed();
    a_key_wakes_the_panel_and_does_nothing_else();
    a_wake_source_follows_the_action_table();
    presence_is_reported_with_its_age_and_woken_only_when_off();
    the_server_sets_and_holds_the_display();
    the_server_darkens_the_display_until_a_wake_source();
    the_page_drag();
    printf("system gestures: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
