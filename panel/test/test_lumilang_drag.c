/* A drag's arithmetic, asked directly: position to value, the gesture range
 * against the value range, wrap and accumulate, relative travel, the step a
 * release snaps to, and where the finger is read: the slop, the dead zone
 * and the grab area. @req UI-57
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -o test_lumilang_drag test_lumilang_drag.c -I../main -lm && ./test_lumilang_drag
 */
#include <stdio.h>

#include "lumilang_drag_math.h"

static int checks, fails;

static void near(double got, double want, const char *what)
{
    checks++;
    if (fabs(got - want) > 1e-6) {
        fails++;
        printf("  FAIL  %s: got %.6f, want %.6f\n", what, got, want);
    } else {
        printf("  ok    %s\n", what);
    }
}

static drag_axis_t axis(unsigned char kind, double min, double max)
{
    drag_axis_t a = { .min = min, .max = max, .kind = kind, .min_radius = 15, .max_radius = 50 };
    return a;
}

static void linear(void)
{
    drag_axis_t vol = axis(DRAG_X, 0, 100);
    near(drag_linear_value(&vol, 25), 25, "a slider at 25% of its track is 25");
    near(drag_linear_value(&vol, -10), 0, "a finger left of the track clamps to min");
    near(drag_linear_value(&vol, 130), 100, "and right of it to max");
    drag_axis_t lvl = axis(DRAG_Y, 0, 100);
    lvl.reverse = true;   /* direction: to_top */
    near(drag_linear_value(&lvl, 20), 80, "a level growing to_top reads 80 a fifth of the way down");
    drag_axis_t pan = axis(DRAG_X, -90, 90);
    near(drag_linear_value(&pan, 50), 0, "an XY pad's centre is the middle of its range");
}

/* A 270-degree knob from 135 to 45, clockwise, onto 16-30 in 0.5 steps. */
static drag_axis_t knob(void)
{
    drag_axis_t k = axis(DRAG_ANGLE, 16, 30);
    k.min_angle = 135;
    k.max_angle = 45;
    k.step = 0.5;
    return k;
}

static void polar(void)
{
    double r, a;
    drag_polar(50, 10, &r, &a);
    near(r, 40, "a point above the centre is 40 out");
    near(a, 270, "at twelve o'clock, 270 degrees");
    drag_axis_t k = knob();
    near(drag_sweep(&k), 270, "the knob's gesture range is 270 degrees");
    near(drag_from_frac(&k, drag_theta_at(&k, 270) / drag_sweep(&k)), 23, "twelve o'clock is the middle: 23");
    near(drag_theta_at(&k, 135), 0, "135 degrees is the start of the range");
    near(drag_theta_at(&k, 80), 270, "a press in the gap near 45 takes the max end");
    near(drag_theta_at(&k, 100), 0, "and near 135 the min end");
    double t = drag_theta_move(&k, 260, 40, 60);
    near(t, 270, "a finger going on through the gap stays at the max end, no jump to min");
    t = drag_theta_move(&k, 10, 140, 120);
    near(t, 0, "and backwards past the start stays at min");
    drag_axis_t ring = axis(DRAG_ANGLE, 0, 360);
    near(drag_sweep(&ring), 360, "no gesture range is a full turn");
    near(drag_theta_move(&ring, 350, 350, 20), 20, "a full-turn absolute drag wraps through 0");
    drag_axis_t rad = axis(DRAG_RADIUS, 0, 100);
    near(drag_radius_value(&rad, 32.5), 50, "a radius part maps its ring 15..50 onto the value");
    near(drag_radius_value(&rad, 5), 0, "inside the ring is min");
    drag_axis_t ccw = knob();
    ccw.reverse = true;
    near(drag_from_frac(&ccw, drag_theta_at(&ccw, 135) / drag_sweep(&ccw)), 30,
         "counter_clockwise puts max at min_angle");
}

static void relative(void)
{
    drag_axis_t spin = axis(DRAG_ANGLE, 0, 360);
    spin.wrap = true;
    spin.step = 45;
    near(drag_relative(&spin, 350, drag_turn(350, 20)), 20, "a ring spun past 360 wraps to 20");
    near(drag_turn(350, 20), 30, "the short turn from 350 to 20 is +30");
    near(drag_turn(20, 350), -30, "and back is -30");
    drag_axis_t k = knob();
    near(drag_relative(&k, 23, 135), 30, "a relative knob moves its range per its 270 degrees, clamped");
    drag_axis_t jog = axis(DRAG_ANGLE, 0, 100);
    near(drag_relative(&jog, drag_relative(&jog, 0, 90), 90), 50, "without wrap, turns accumulate: two quarters are half");
    drag_axis_t vol = axis(DRAG_X, 0, 100);
    near(drag_relative(&vol, 40, 10), 50, "a relative slider moves by the finger's travel");
}

/* A finger's samples {radius, angle} through a knob, fed as drag_track() feeds them. */
static double drive(const drag_axis_t *a, bool relative, const double pts[][2], int n, double value)
{
    bool dead = pts[0][0] < a->min_radius;
    double prev = pts[0][1];
    double theta = relative ? 0.0 : dead ? drag_to_frac(a, value) * drag_sweep(a) : drag_theta_at(a, prev);
    for (int s = 1; s < n; s++) {
        value = drag_angle_step(a, relative, dead, pts[s][0], value, &theta, prev, pts[s][1]);
        dead = pts[s][0] < a->min_radius;
        if (!dead) prev = pts[s][1];
    }
    return value;
}

static void zones(void)
{
    drag_axis_t dial = knob();
    dial.min_radius = 10;
    const double through[][2] = { { 40, 270 }, { 40, 300 }, { 5, 123 } };
    near(drive(&dial, true, through, 3, 20), 20 + 14.0 * 30 / 270, "a relative knob holds its value inside the dead zone");
    const double out[][2] = { { 40, 270 }, { 40, 300 }, { 5, 123 }, { 40, 120 }, { 40, 150 } };
    near(drive(&dial, true, out, 5, 20), 20 + 14.0 * 60 / 270,
         "and leaves it re-anchored: only the 60 degrees turned outside move it, no jump across the centre");
    const double abs_out[][2] = { { 40, 270 }, { 5, 200 }, { 40, 150 } };
    near(drive(&dial, false, abs_out, 3, 23), drag_from_frac(&dial, drag_theta_at(&dial, 150) / 270),
         "an absolute knob leaving the centre lands on the finger");
    drag_axis_t free = axis(DRAG_ANGLE, 0, 100);
    free.travel = 270;
    near(drag_relative(&free, 0, 135), 50, "a relative angle with no range of its own moves its whole range in 270 degrees");
    drag_axis_t fader = axis(DRAG_Y, -60, 10);
    fader.travel = 250;   /* 40 mm over a 16 mm box: 250% of it */
    near(drag_relative(&fader, -60, 125), -25, "`travel` maps its finger distance onto the range whatever the box's size");
    near(drag_relative(&fader, -60, 400), 10, "and past the node's edge the finger still drives it, to max");
    near(drag_dead_default(50, 5), 12.5, "the default dead zone is a quarter of the outer radius");
    near(drag_dead_default(50, 20), 20, "or 3 mm where that is larger");
}

static void slop(void)
{
    near(drag_slop(5, 5, 12, -1), DRAG_WAIT, "below the slop the press waits: a tap");
    near(drag_slop(13, 2, 12, DRAG_X), DRAG_TAKE, "past it along a slider's axis the drag takes it");
    near(drag_slop(2, 13, 12, DRAG_X), DRAG_YIELD, "across a horizontal slider's axis it goes to the scroll");
    near(drag_slop(13, 2, 12, DRAG_Y), DRAG_YIELD, "and across a vertical one's");
    near(drag_slop(2, 13, 12, -1), DRAG_TAKE, "a 2-D or polar drag takes any direction");
    near(drag_slop(0, 0, 0, DRAG_X), DRAG_TAKE, "slop 0: the first move drags");
    near(drag_pad_auto(300, 18, 42), 12, "a 3 mm track's grab area grows 2 mm each side, to 7 mm");
    near(drag_pad_auto(300, 42, 42), 0, "a 7 mm one needs no pad");
}

/* The key padded 9 px whose grab area holds (x, y) with the nearest centre, as zone_walk() picks; -1 none. */
static int pick(const zone_box_t *k, int n, int32_t x, int32_t y)
{
    int best = -1;
    int64_t d2 = INT64_MAX;
    for (int i = 0; i < n; i++)
        if (zone_holds(k[i], 9, x, y) && zone_d2(k[i], x, y) < d2) best = i, d2 = zone_d2(k[i], x, y);
    return best;
}

/* Grab areas: three 24 px keys, two in one row 12 px apart and one below. @req UI-64 */
static void grab(void)
{
    const zone_box_t k[] = { { 0, 0, 23, 23 }, { 36, 0, 59, 23 }, { 0, 36, 23, 59 } };
    near(zone_holds(k[0], 9, -6, 12), 1, "a key padded 9 px holds a point 6 px off its box");
    near(zone_holds(k[0], 0, -6, 12), 0, "and without a pad does not");
    near(pick(k, 3, 12, 28), 0, "4 px below the upper key, in both pads: the upper key's centre is nearer");
    near(pick(k, 3, 12, 32), 2, "8 px below it: the lower key, across rows");
    int32_t x = -6, y = 30;
    zone_clamp(k[0], &x, &y);
    near(x, 0, "a point off the box moves in to its edge");
    near(y, 23, "on both axes, by the least distance");
}

static void snapping(void)
{
    drag_axis_t k = knob();
    near(drag_snap(&k, 22.3), 22.5, "22.3 snaps to 22.5");
    near(drag_snap(&k, 22.2), 22.0, "22.2 snaps to 22");
    near(drag_snap(&k, 30.4), 30, "a snap never leaves the range");
    drag_axis_t spin = axis(DRAG_ANGLE, 0, 360);
    spin.wrap = true;
    spin.step = 45;
    near(drag_snap(&spin, 350), 0, "a wrapping ring snaps 350 to 0, not 360");
    near(drag_ease_target(&spin, 350, 0), 360, "and eases there forwards, the short way");
    near(drag_snap(&spin, 20), 0, "20 snaps back to 0");
    drag_axis_t cont = axis(DRAG_X, 0, 100);
    near(drag_snap(&cont, 33.3), 33.3, "no step: continuous");
}

int main(void)
{
    linear();
    polar();
    relative();
    zones();
    slop();
    grab();
    snapping();
    printf("UI-57 drag maths: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
