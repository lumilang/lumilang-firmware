/* A drag's arithmetic, asked directly: position to value, the dead zone,
 * the gesture range against the value range, wrap and accumulate, relative
 * travel and the step a release snaps to. @req UI-57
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
    snapping();
    printf("UI-57 drag maths: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
