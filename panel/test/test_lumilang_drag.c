/* A drag's arithmetic, asked directly: position to value, the gesture range
 * against the value range, wrap and accumulate, relative travel, the step a
 * release snaps to, and where the finger is read: the slop, the dead zone
 * and the grab area; and a knob's blend of turn and height by the finger's distance
 * from it (#1268); lumilang_math.h's integer forms and the arc's value map, exactly.
 * @req UI-57 @req UI-68 @req UI-7 @req FMT-30 @req SEC-22
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -o test_lumilang_drag test_lumilang_drag.c -I../../lumilang/engine -I../../lumilang/include -lm && ./test_lumilang_drag
 */
#include <stdio.h>

#include "lumilang_drag_math.h"
#include "lumilang_zone_math.h"
#include "lumilang_math.h"
#define LUMILANG_AMALGAMATION   /* lumilang_native.inc's value map, alone */
#include "lumilang_native.inc"
#include "theme/lumilang_theme_data.h"   /* LUMILANG_SIN_Q, the table fx_sin_deg() reads: the firmware links it from lumilang_theme.c */

static int checks, fails;

static void near(double got, double want, const char *what)
{
    checks++;
    if (fabs(got - want) > 1e-4) {   /* the drag's arithmetic is single precision: 7 digits of 0-360 */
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
    near(drag_absolute(&vol, 25), 25, "a slider at 25% of its track is 25");
    near(drag_absolute(&vol, -10), 0, "a finger left of the track clamps to min");
    near(drag_absolute(&vol, 130), 100, "and right of it to max");
    drag_axis_t lvl = axis(DRAG_Y, 0, 100);
    lvl.reverse = true;   /* direction: to-top */
    near(drag_absolute(&lvl, 20), 80, "a level growing to-top reads 80 a fifth of the way down");
    drag_axis_t pan = axis(DRAG_X, -90, 90);
    near(drag_absolute(&pan, 50), 0, "an XY pad's centre is the middle of its range");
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

/* An absolute angle part `deg` degrees into its range, its finger turned by `turn` degrees inside the knob. */
static double turned(const drag_axis_t *a, double deg, double turn)
{
    double v = drag_from_frac(a, deg / drag_sweep(a));
    return drag_written(a, false, drag_angle_step(a, false, false, 50, v, 0, drag_frac(a, turn)));
}

static void polar(void)
{
    float radius;
    drag_reach(0, -80, 100, 100, 0, &radius, NULL);
    near(radius, 40, "a point above the centre is 40 out");
    near(drag_angle(0, -80), 270, "at twelve o'clock, 270 degrees");
    near(drag_angle(60, 60), 45, "equal px offsets are 45 degrees, however wide the box: the angle is the finger's, not the box's");
    drag_axis_t k = knob();
    near(drag_sweep(&k), 270, "the knob's gesture range is 270 degrees");
    near(drag_land(&k, 270), 23, "twelve o'clock is the middle: 23");
    near(drag_land(&k, 135), 16, "135 degrees is the start of the range");
    near(drag_land(&k, 80), 30, "a press in the gap near 45 takes the max end");
    near(drag_land(&k, 100), 16, "and near 135 the min end");
    near(turned(&k, 260, drag_turn(40, 60)), 30, "a finger going on through the gap stays at the max end, no jump to min");
    near(turned(&k, 10, drag_turn(140, 120)), 16, "and backwards past the start stays at min");
    drag_axis_t ring = axis(DRAG_ANGLE, 0, 360);
    near(drag_sweep(&ring), 360, "no gesture range is a full turn");
    near(turned(&ring, 350, drag_turn(350, 20)), 20, "a full-turn absolute drag wraps through 0");
    drag_axis_t rad = axis(DRAG_RADIUS, 0, 100);
    near(drag_absolute(&rad, 32.5), 50, "a radius part maps its ring 15..50 onto the value");
    near(drag_absolute(&rad, 5), 0, "inside the ring is min");
    drag_axis_t ccw = knob();
    ccw.reverse = true;
    near(drag_land(&ccw, 135), 30, "counter-clockwise puts max at min-angle");
}

/* A relative part's value after moves of `deltas` from `v`, as drag_track() steps it: a running value, kept in range when written. */
static double moved(const drag_axis_t *a, double v, const double *deltas, int n)
{
    for (int i = 0; i < n; i++) v = drag_relative(a, v, deltas[i]);
    return drag_written(a, true, v);
}

/* A cyclic full-turn ring, 0-360 in steps of `step`. */
static drag_axis_t spinner(double step)
{
    drag_axis_t spin = axis(DRAG_ANGLE, 0, 360);
    spin.wrap = true;
    spin.step = step;
    return spin;
}

static void relative(void)
{
    drag_axis_t spin = spinner(45);
    near(moved(&spin, 350, (double[]) { drag_turn(350, 20) }, 1), 20, "a ring spun past 360 wraps to 20");
    near(drag_turn(350, 20), 30, "the short turn from 350 to 20 is +30");
    near(drag_turn(20, 350), -30, "and back is -30");
    drag_axis_t k = knob();
    near(moved(&k, 23, (double[]) { 135 }, 1), 30, "a relative knob moves its range per its 270 degrees, clamped");
    drag_axis_t jog = axis(DRAG_ANGLE, 0, 100);
    near(moved(&jog, 0, (double[]) { 90, 90 }, 2), 50, "without wrap, turns accumulate: two quarters are half");
    drag_axis_t vol = axis(DRAG_X, 0, 100);
    near(moved(&vol, 40, (double[]) { 10 }, 1), 50, "a relative slider moves by the finger's travel");
    /* The excavator's boom: -10..60 over 70 degrees, turned 40 past max and back 15 in one stroke. */
    drag_axis_t boom = axis(DRAG_ANGLE, -10, 60);
    boom.max_angle = 70;
    double past[] = { 10, 10, 10, 10, 10, 10, 10, 10, -5, -5, -5 };
    near(moved(&boom, 40, past, 8), 60, "a relative knob turned past its end stays there");
    near(moved(&boom, 40, past, 11), 60, "and a finger coming back 15 of the 60 degrees it ran on is still past it: no value moves");
    near(moved(&boom, 40, (double[]) { 60, -50 }, 2), 50, "back across the end, the value moves only by the turn after it: 40 + 60 - 50");
    near(moved(&vol, 40, (double[]) { 80, -30 }, 2), 90, "a relative slider run 20 past max and back 30 is at 90, the finger's place");
    near(moved(&vol, 40, (double[]) { -70, 20 }, 2), 0, "and run 30 below min and back 20, still at min");
    spin.step = 0;
    near(moved(&spin, 350, (double[]) { 30, -40 }, 2), 340, "a cyclic part has no end to run past: it wraps both ways");
    drag_axis_t abs = knob();
    double v = drag_from_frac(&abs, 260.0 / 270);   /* 10 degrees short of the max end */
    v = drag_angle_step(&abs, false, false, 50, v, 0, drag_frac(&abs, 30));
    near(drag_written(&abs, false, v), 30, "an absolute knob turned 20 degrees into its gap stays at max");
    v = drag_angle_step(&abs, false, false, 50, v, 0, drag_frac(&abs, -10));
    near(drag_written(&abs, false, v), 30, "and coming back 10 degrees, still in the gap, stays there");
    v = drag_angle_step(&abs, false, false, 50, v, 0, drag_frac(&abs, -27));
    near(drag_written(&abs, false, v), 30 - 14.0 * 17 / 270, "out of the gap it follows the finger again, from the end");
}

#define PI 3.14159265358979323846

static char ctx[96];   /* what a run of checks is about, in front of each one's text */

/* near() with what the run is about (ctx) in front of the text. */
static void chk(double got, double want, const char *what)
{
    char msg[256];
    snprintf(msg, sizeof msg, "%s%s", ctx, what);
    near(got, want, msg);
}

static void yes(bool cond, const char *what) { chk(cond ? 1 : 0, 1, what); }

/* A finger path in px from a knob's centre, y down, and the knob: diameter, centre height and display height in px. */
typedef struct { double dx, dy; } pt_t;
typedef struct { double d, cy, h, pad; } geom_t;   /* pad: the knob's grab pad, px */
typedef struct { bool rel, rev; } how_t;   /* relative or absolute; counter-clockwise or not */

enum { MAXPT = 2000 };

static pt_t path[MAXPT];
static double val[MAXPT];   /* the knob's value at each sample of `path` */

static const char *name(how_t m)
{
    return m.rel ? (m.rev ? "relative, ccw" : "relative") : (m.rev ? "absolute, ccw" : "absolute");
}

/* The point `rad` px out from the centre at `deg` degrees. */
static pt_t at(double rad, double deg)
{
    return (pt_t) { rad * cos(deg * PI / 180.0), rad * sin(deg * PI / 180.0) };
}

/* Sample `sample` of `path` as the drag reads it: radius, angle and rho about the knob's centre, for a finger anywhere (the
 * path's points are not whole px: polar_in_integers() holds the integer read to this one). */
static void read_at(geom_t geometry, int sample, double *radius, double *angle, double *touch)
{
    double distance = hypot(path[sample].dx, path[sample].dy);
    *radius = distance * 100 / geometry.d;
    *angle = drag_wrap360(atan2(path[sample].dy, path[sample].dx) * 180 / PI);
    *touch = (2 * distance - 2 * geometry.pad) / geometry.d;
}

/* `path[0..n)` stepped as the renderer does, into `val`: a turn by its angle, a rise by its height. */
static void run(const drag_axis_t *a, bool relative, geom_t g, int n, double value)
{
    double radius, ang, touch;
    read_at(g, 0, &radius, &ang, &touch);
    double prev = ang, py_prev = g.cy + path[0].dy;
    value = drag_angle_step(a, relative, true, radius, value, ang, 0);   /* the press: an absolute knob lands */
    val[0] = drag_written(a, relative, value);
    bool dead = radius < a->min_radius;
    for (int s = 1; s < n; s++) {
        read_at(g, s, &radius, &ang, &touch);
        double py = g.cy + path[s].dy;
        value = drag_angle_step(a, relative, dead, radius, value, ang,
                                drag_blend(a, touch, drag_turn(prev, ang), py_prev - py, g.d, g.cy, g.h));
        dead = radius < a->min_radius;
        prev = ang;
        py_prev = py;
        val[s] = drag_written(a, relative, value);
    }
}

/* Extend `path` (holding `n` samples) by a straight run of 1 px steps to (x1, y1); the new count. */
static int line(int n, double x1, double y1)
{
    pt_t from = path[n - 1];
    double len = ceil(hypot(x1 - from.dx, y1 - from.dy)), sx = (x1 - from.dx) / len, sy = (y1 - from.dy) / len;
    int i = 0;
    while (i++ < len) path[n++] = (pt_t) { from.dx + sx * i, from.dy + sy * i };
    return n;
}

/* `path` as one-degree steps along a circle of radius `rad` px, `from` to `to` degrees (clockwise when to > from). */
static int arc(double rad, double from, double to)
{
    int n = 1 + (int) ceil(fabs(to - from));
    for (int k = n; k--;) path[k] = at(rad, from + (to - from) * k / (n - 1));
    return n;
}

/* The biggest single change, and the lowest and highest, over the samples from `first`, out to at least `rho` radii. */
typedef struct { double big, lo, hi; } span_t;

static span_t steps(int n, int first, double rho, double radius)
{
    span_t s = { 0, 1e9, -1e9 };
    for (int i = first > 0 ? first : 1; i < n; i++) {
        if (hypot(path[i].dx, path[i].dy) / radius < rho) continue;
        double d = val[i] - val[i - 1];
        s.big = fmax(s.big, fabs(d));
        s.lo = fmin(s.lo, d);
        s.hi = fmax(s.hi, d);
    }
    return s;
}

/* `path[0..n)` through mode `m` from `start`, and its steps from sample `first` at `rho` radii out. */
static span_t trace(how_t m, geom_t g, int n, double start, int first, double rho)
{
    drag_axis_t kn = knob();
    kn.reverse = m.rev;
    run(&kn, m.rel, g, n, start);
    return steps(n, first, rho, g.d / 2);
}

/* A finger's samples {radius, angle} in the box's 0-100 through a knob, fed as drag_track() feeds them; the value it ends on. */
static double drive(const drag_axis_t *a, bool relative, const double pts[][2], int n, double value)
{
    for (int s = 0; s < n; s++) path[s] = at(pts[s][0], pts[s][1]);
    run(a, relative, (geom_t) { 100, 50, 100, 0 }, n, value);
    return val[n - 1];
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
    near(drive(&dial, false, abs_out, 3, 23), drag_land(&dial, 150),
         "an absolute knob leaving the centre lands on the finger");
    drag_axis_t free = axis(DRAG_ANGLE, 0, 100);
    free.travel = 270;
    near(moved(&free, 0, (double[]) { 135 }, 1), 50, "a relative angle with no range of its own moves its whole range in 270 degrees");
    drag_axis_t fader = axis(DRAG_Y, -60, 10);
    fader.travel = 250;   /* 40 mm over a 16 mm box: 250% of it */
    near(moved(&fader, -60, (double[]) { 125 }, 1), -25, "`travel` maps its finger distance onto the range whatever the box's size");
    near(moved(&fader, -60, (double[]) { 400 }, 1), 10, "and past the node's edge the finger still drives it, to max");
    /* In along a ray, through the centre, out along the opposite one, at px a finger reports: only rounding moves it. */
    double rays[24][2];
    for (int i = 0; i < 24; i++) {
        double t = i < 12 ? 40 - i * 4 : (i - 11) * 4, deg = i < 12 ? 330 : 150;
        double x = round(50 + t * cos(deg * PI / 180)), y = round(50 + t * sin(deg * PI / 180));
        rays[i][0] = hypot(x - 50, y - 50);
        rays[i][1] = drag_wrap360(atan2(y - 50, x - 50) * 180 / PI);
    }
    double crossed = drive(&dial, true, (const double (*)[2]) rays, 24, 20);
    yes(fabs(crossed - 20) < 0.1, "a relative knob driven in and out through its centre on px-rounded rays moves under a fifth of a step, no jump");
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
    near(zone_pad_auto(300, 18, 42), 12, "a 3 mm track's grab area grows 2 mm each side, to 7 mm");
    near(zone_pad_auto(300, 42, 42), 0, "a 7 mm one needs no pad");
}

/* The key padded 9 px whose grab area holds (x, y) with the nearest centre, as zone_walk() picks; -1 none. */
static int pick(const zone_box_t *k, int n, int32_t x, int32_t y)
{
    int best = -1;
    int32_t d2 = INT32_MAX;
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
    near(zone_d2((zone_box_t) { 0, 0, 0, 0 }, 30000, -30000), 2.0 * INT16_MAX * INT16_MAX, "far off on both axes it caps, in 32 bits");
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
    drag_axis_t spin = spinner(45);
    near(drag_snap(&spin, 350), 0, "a wrapping ring snaps 350 to 0, not 360");
    near(drag_ease_target(&spin, 350, 0), 360, "and eases there forwards, the short way");
    near(drag_snap(&spin, 20), 0, "20 snaps back to 0");
    drag_axis_t cont = axis(DRAG_X, 0, 100);
    near(drag_snap(&cont, 33.3), 33.3, "no step: continuous");
}

static void weight(void)
{
    chk(drag_turn_weight(0.0), 1, "the turn owns a finger in the knob");
    chk(drag_turn_weight(1.0), 1, "and on its rim");
    chk(drag_turn_weight(2.0), 0, "and none of it 2 radii out");
    chk(drag_turn_weight(5.0), 0, "or beyond");
    bool falls = true, beside = true;
    double big = 0;
    for (double rho = 0.0; rho < 3.0; rho += 0.001) {
        double w = drag_turn_weight(rho), w2 = drag_turn_weight(rho + 0.001);
        if (w2 > w + 1e-12 || w < 0 || w > 1) falls = false;
        big = fmax(big, fabs(w2 - w));
        /* beside a knob a turn is at most 1/rho of the height's gain, so height wins while w <= rho * (1 - w) */
        if (rho >= 1.25 && w > rho * (1 - w) + 1e-12) beside = false;
    }
    yes(drag_turn_weight(1.1) > 0.75 && drag_turn_weight(1.15) > 0.65, "a finger just outside the ring (1.1, 1.15 radii) still mostly turns it");
    yes(falls, "the weight only ever falls, from 1 to 0");
    yes(big < 0.005, "and falls smoothly: no step of 1/1000 radius moves it by half a percent");
    yes(beside, "from 1.25 radii out the height outweighs a turn that runs against it");
}

/* Circling at 0.6..1 radii, a finger's height never counts: the turn alone moves the value. */
static void inside(void)
{
    drag_axis_t a = knob();
    bool alone = true;
    for (double rho = 0.6; rho <= 1.0001; rho += 0.1)
        for (double up = -30; up <= 30; up += 15) alone &= drag_blend(&a, rho, 27, up, 100, 120, 240) == drag_frac(&a, 27);
    yes(alone, "at 0.6 to 1 radii a finger's rise, up or down, adds exactly nothing to the turn");
}

static float coord_at(drag_box_t area, int32_t px, int32_t py, int which)
{
    return drag_coordinates(area, px, py, DRAG_PART(which), 1, 0).c[which];
}

/* A fader's value with the pointer at row `py`: 11 wide, `bh` tall at the origin, `pad` on every side (audio_mixer on 320x240: 16 padded), -60..10 to-top. */
static double fader_at(int32_t bh, int32_t pad, int32_t py)
{
    drag_box_t box = { 0, 0, 10, bh - 1 }, in = { pad, pad, 10 - pad, bh - 1 - pad };
    drag_axis_t f = axis(DRAG_Y, -60, 10);
    f.reverse = true;
    return drag_absolute(&f, coord_at(drag_area(in, box), 5, py, DRAG_Y));
}

/* Padding wider than the box leaves no content width; the drag still tracks along the other axis. */
static void narrow_fader(void)
{
    /* 100 rows, content rows 16..83 */
    chk(fader_at(100, 16, 0), 10, "narrow padded fader: a finger above its content reads max");
    chk(fader_at(100, 16, 99), -60, "and below it, min");
    chk(fader_at(100, 16, 16), 10, "the content's top row is max");
    chk(fader_at(100, 16, 50), 10 - 70 * (50 - 16) / 68.0, "row 50 is its share of the content height");
    int steady = 0;
    for (int y = 1; y < 100; y++)
        steady += fader_at(100, 16, y) <= fader_at(100, 16, y - 1);
    chk(steady, 99, "each row down lowers the value, so each row up raises it");
    yes(fader_at(100, 16, 20) > -25 && fader_at(100, 16, 80) < -25, "above the middle reads above -25, below it below");
    chk(fader_at(100, 0, 25), 10 - 70 * 0.25, "an unpadded one follows the same rule");
    drag_box_t a = drag_area((drag_box_t) { 16, 16, -6, 83 }, (drag_box_t) { 0, 0, 10, 99 });
    yes(a.x1 == 0 && a.x2 == 10 && a.y1 == 16 && a.y2 == 83, "only the emptied axis falls back to the whole box");
    drag_box_t none = { 5, 5, 4, 4 };
    yes(coord_at(none, 9, 9, DRAG_X) == 50 && coord_at(none, 9, 9, DRAG_Y) == 50 && coord_at(none, 9, 9, DRAG_RADIUS) == 0, "a box empty on both axes is all centre");
}

static void vertical(void)
{
    chk(drag_vertical_travel(270, 100, 120, 240), 170, "a knob's travel is capped by the room from its far edge: 170 of 240 px");
    chk(drag_vertical_travel(270, 100, 20, 240), 70, "and by the far edge below it at the top of the display");
    chk(drag_vertical_travel(270, 20, 120, 240), 270 * PI / 360 * 20, "a small knob's is the length of its rim's arc");
    chk(drag_vertical_travel(360, 20, 120, 240), 20 * PI, "a full-turn knob's is half its rim: its sweep's arc");
    chk(drag_vertical_travel(270, 100, -50, 240), 50, "a centre off the display counts as at its edge");
    drag_axis_t cw = knob(), rev = knob();
    rev.reverse = true;
    chk(drag_rise(17, 170), 0.1, "a rise of a tenth of the travel is a tenth of the range");
    chk(drag_blend(&cw, 3, 90, 17, 100, 120, 240), 0.1, "and it is all of a finger's move 3 radii out");
    chk(drag_blend(&rev, 3, 90, 17, 100, 120, 240), 0.1, "a reversed part's too, so that up still raises its value");
    chk(drag_rise(17, 0), 0, "no travel, no rise");
}

static const geom_t BIG = { 200, 120, 240, 0 };    /* a 34 mm knob on a 240 px display at 150 dpi */
static const geom_t SMALL = { 100, 120, 240, 0 };   /* a 17 mm one */
static const geom_t PADDED = { 71, 120, 240, 12 };   /* a 12 mm one with a 2 mm grab pad, audio_mixer's */

#define LO (knob().min)
#define HI (knob().max)

/* `path` as one straight run from (x0, y0) to (x1, y1); its count. */
static int seg(double x0, double y0, double x1, double y1)
{
    path[0] = (pt_t) { x0, y0 };
    return line(1, x1, y1);
}

/* The height travel of the knob on the display `g`, and `path[0..n)` run through it by height alone. */
static double room(geom_t g)
{
    drag_axis_t ra = knob();
    return drag_vertical_travel(drag_travel(&ra), g.d, g.cy, g.h);
}

static void by_height(geom_t g, int n, double start)
{
    drag_axis_t bh = knob();
    run(&bh, true, g, n, start);
}

/* The path in `path[0..n)` from the value 23: no step of it over 0.1, so no jump. */
static void smooth(how_t m, int n, const char *what)
{
    yes(trace(m, BIG, n, 23, 1, 0).big < 0.1, what);
}

static void circle(how_t m)
{
    int n = arc(0.8 * BIG.d / 2, 180, 540);
    span_t s = trace(m, BIG, n, 23, 1, 0);
    yes(m.rev ? s.hi <= 1e-9 : s.lo >= -1e-9, "a full circle inside the knob only turns it the finger's way");
    chk(val[n - 1], m.rev ? LO : HI, "and takes it to the end of its range");
}

/* Leave over the rim, then up: no jump, and from `rho` radii out on the way up it never falls. */
static void leave(how_t m, double a0, double a1, double up, double rho, const char *what)
{
    double R = BIG.d / 2;
    int arcn = arc(0.9 * R, a0, a1), n = line(arcn, path[arcn - 1].dx, -up * R);
    smooth(m, n, what);
    span_t s = trace(m, BIG, n, 23, arcn, rho);
    yes(s.lo >= -1e-9 && (rho > 0 || s.hi > 0.005), "and on up it never falls");
}

/* Straight up and down beside the small knob, each side, at several distances. */
static void beside(how_t m)
{
    double R = SMALL.d / 2;
    for (int side = -1; side <= 1; side += 2)
        for (double dist = 1.25; dist < 3.1; dist += 0.25) {
            double x = side * dist * R;
            snprintf(ctx, sizeof ctx, "%s, %s of it at %.2f radii: ", name(m), side < 0 ? "left" : "right", dist);
            span_t up = trace(m, SMALL, seg(x, 1.6 * R, x, -1.6 * R), LO, 1, 0);
            span_t dn = trace(m, SMALL, seg(x, -1.6 * R, x, 1.6 * R), HI, 1, 0);
            yes(up.lo >= -1e-9 && dn.hi <= 1e-9 && (!m.rel || (up.hi > 0 && dn.lo < 0)), "up never lowers it, down never raises it");
            yes(up.big < 0.1 && dn.big < 0.1, "and a step of a pixel moves it by under a percent of its range");
        }
}

/* From 2 radii out the height alone moves it: two radii of rise is 2R / travel of the range. */
static void beyond(void)
{
    double half = SMALL.d / 2;
    int n = seg(2.5 * half, half, 2.5 * half, -half);
    by_height(SMALL, n, LO);
    chk(val[n - 1], LO + (HI - LO) * 2 * half / room(SMALL), "beyond 2 radii, the rise alone moves the value: 2R of the travel");
}

/* A finger circling a padded knob at `rho` radii of its grab area, each way: it turns the value the finger's way at every step. */
static void grab_circle(how_t m, double rho)
{
    double rad = rho * PADDED.d / 2 + PADDED.pad;   /* px from the centre: `rho` radii of the box grown by its pad */
    for (int dir = -1; dir <= 1; dir += 2) {
        int n = arc(rad, dir < 0 ? 360 : 0, dir < 0 ? 0 : 360);
        span_t s = trace(m, PADDED, n, 23, 1, 0);
        bool up = (dir > 0) != m.rev;   /* clockwise raises a knob, unless counter-clockwise */
        snprintf(ctx, sizeof ctx, "%s, %s at %.2f radii of its grab area: ", name(m), dir < 0 ? "counter-clockwise" : "clockwise", rho);
        yes(up ? s.lo >= -1e-9 && s.hi > 0 : s.hi <= 1e-9 && s.lo < 0, "the finger circling a padded knob only turns it its way");
    }
}

/* Turned one way, then back from the middle of the turn, at the grab area's edge: the value follows the finger, and never runs on. */
static void grab_reverse(how_t m)
{
    double rad = PADDED.d / 2 + PADDED.pad;
    int turn = arc(rad, 0, -150), n = turn;
    for (int deg = -149; deg <= -60; deg++) path[n++] = at(rad, deg);
    span_t there = trace(m, PADDED, turn, 23, 1, 0), back = trace(m, PADDED, n, 23, turn, 0);
    snprintf(ctx, sizeof ctx, "%s: ", name(m));
    yes(m.rev ? there.lo >= -1e-9 && back.hi <= 1e-9 : there.hi <= 1e-9 && back.lo >= -1e-9, "reversed mid-turn, the value reverses with the finger");
}

/* Circling just outside the ring, where the turn still leads, each way from twelve o'clock to the end of the sweep: it reaches that end. */
static void ends(how_t how)
{
    for (double radii = 1.0; radii <= 1.2001; radii += 0.1) {
        snprintf(ctx, sizeof ctx, "%s at %.1f radii: ", name(how), radii);
        int count = arc(radii * BIG.d / 2, 270, 405);
        trace(how, BIG, count, 23, 1, 0);
        chk(val[count - 1], how.rev ? LO : HI, "clockwise to the sweep's end at 45 degrees reaches its end");
        count = arc(radii * BIG.d / 2, 270, 135);
        trace(how, BIG, count, 23, 1, 0);
        chk(val[count - 1], how.rev ? HI : LO, "counter-clockwise to its start at 135 degrees reaches the other");
    }
}

static void blend(void)
{
    for (int mode = 0; mode < 4; mode++) {
        how_t m = { mode & 1, mode & 2 };
        snprintf(ctx, sizeof ctx, "%s: ", name(m));
        circle(m);
        leave(m, 180, 270, 3, 0, "leaving at the top the value has no jump");
        leave(m, 0, -60, 2.5, 1.25, "leaving at the right the value has no jump");
        beside(m);
        for (double rho = 1.0; rho <= 1.1001; rho += 0.1) grab_circle(m, rho);
        grab_reverse(m);
        ends(m);
    }
    ctx[0] = 0;
    beyond();
}

/* From the far edge `from` a full travel `t` toward the other, by height alone: min to max, inside the display. */
static bool leg(geom_t g, double t, double from, double dir, double start, double end)
{
    double to = from + dir * t;
    int n = seg(g.d, from, g.d, to);
    by_height(g, n, start);
    /* travel is single precision: 51.2 px as a float overshoots by ~1e-6, so allow a thousandth of a pixel */
    return g.cy + to >= -1e-3 && g.cy + to <= g.h + 1e-3 && fabs(val[n - 1] - end) < 1e-3;
}

/* A full sweep fits the display: a knob of each size in each place, on a display `h` px high. */
static void sweep(double h)
{
    int cases = 0, bad = 0;
    for (double f = 0.1; f <= 1.0001; f += 0.1)
        for (double c = 0.0; c <= 1.0001; c += 0.125) {
            geom_t g = { f * h, c * h, h, 0 };
            g.cy = drag_clamp(g.cy, g.d / 2, h - g.d / 2);
            cases++;
            if (room(g) > 0 && leg(g, room(g), g.d / 2, -1, LO, HI) && leg(g, room(g), -g.d / 2, 1, HI, LO)) continue;
            bad++;
            printf("  FAIL  a %g px knob centred at %g px does not sweep on a display %g px high\n", g.d, g.cy, h);
        }
    printf("  (%d knob sizes and places on a display %g px high)\n", cases, h);
    chk(bad, 0, "from a knob's far edge, height alone runs it min to max and back without leaving the display");
}

/* A fling's landing step is chosen up front from speed x tau, capped, snapped, eased into an end stop or unwrapped on a
 * ring; its friction decay moves less every frame, starts at the speed that lands it, and ends on the step. @req UI-91 */
static void fling(void)
{
    drag_axis_t a = { .min = 0, .max = 1000, .step = 10 };
    chk(drag_fling_target(&a, 200, 0.0f), 200, "a fling with no speed stays");
    chk(drag_fling_target(&a, 200, 1.0f), 530, "1 a ms carries 325 on, 525 snapped to 530");
    yes(drag_fling_target(&a, 200, 2.0f) > drag_fling_target(&a, 200, 1.0f), "twice the speed goes further");
    chk(drag_fling_target(&a, 200, 100.0f), 1000, "a fling past the end stops at it");
    chk(drag_fling_target(&a, 0, 1000.0f) <= 0 + 0.82f * 1000 ? 1 : 0, 1, "the speed is capped: at most 0.81 of the range");
    drag_axis_t ring = { .min = 0, .max = 360, .step = 30, .wrap = true };
    chk(drag_fling_target(&ring, 300, 0.4f), 420, "a ring flung past its end runs on, unwrapped (300 + 130, snapped)");
    chk(drag_keep(&ring, drag_fling_target(&ring, 300, 0.4f)), 60, "and lands at 60 once wrapped");
    /* the trajectory, a 33 ms frame at a time */
    float to = drag_fling_target(&a, 200, 1.0f), last = 200, prev_d = 1e9f;
    int32_t ms = drag_fling_ms(&a, 200, to);
    bool shrinks = true;
    for (int32_t millisecond = 33; millisecond < ms; millisecond += 33) {
        float x = drag_fling_at(200, to, millisecond, ms), d = x - last;
        shrinks &= d > 0.0f && d < prev_d;
        prev_d = d;
        last = x;
    }
    yes(shrinks, "every frame of a fling moves less than the one before, and never back");
    yes(to - last < 0.001f * (to - 200) + 0.05f && to - last < prev_d, "the last step onto the target is smaller still: no stop");
    yes(fabsf((drag_fling_at(200, to, 1, ms) - 200) / ((to - 200) / DRAG_FLING_TAU_MS) - 1) < 0.01f, "it starts at the speed that lands on the step, within 1 %");
    yes(ms >= DRAG_FLING_TAU_MS && ms <= 5 * DRAG_FLING_TAU_MS, "and runs one to five tau");
    chk(drag_fling_ms(&a, 200, 200), 0, "no distance, no fling");
    drag_axis_t unit = { .min = 0, .max = 1000, .step = 50 };   /* eps 1 */
    chk(drag_fling_ms(&unit, 0, 100), 1496, "100 eps away runs floor(325 ln 100) = 1496 ms");
    chk(drag_fling_ms(&unit, 0, 2), DRAG_FLING_TAU_MS, "2 eps away runs one tau, the least");
    chk(drag_fling_ms(&unit, -1e30f, 1e30f), 5 * DRAG_FLING_TAU_MS, "and an endless distance five, the most");
    double worst = 0;
    for (int32_t millisecond = 0; millisecond < ms; millisecond++) {   /* the integer decay against the double one, every ms */
        double exact = 200 + (to - 200) * (1 - exp(-millisecond / 325.0)) / (1 - exp(-ms / 325.0));
        worst = fmax(worst, fabs(drag_fling_at(200, to, millisecond, ms) - exact) / (to - 200));
    }
    yes(worst < 1e-6, "every ms of the integer decay is within a millionth of the fling of e^(-t/tau)");
    chk(drag_fling_at(200, to, ms, ms), to, "and it ends on the step");
}

/* The integer fling against the exact double one over a fixed-seed draw of spans (1 to 1e6), steps, starts, directions and speeds. @req UI-91 */
static void fling_accuracy(void)
{
    static const double spans[] = { 1, 10, 100, 360, 1000, 65535, 1e6 }, steps[] = { 0, 0, 0.5, 0.1, 0.01, 1e-3, 1e-4 };
    uint32_t seed = 12345;
    int flings = 0, dormant = 0, off_by_one = 0;
    double worst_length = 0, worst_path = 0;
    for (int draw = 0; draw < 3000; draw++) {
        double unit[4];
        for (int part = 0; part < 4; part++) {
            seed = seed * 1664525u + 1013904223u;
            unit[part] = (seed >> 8) / 16777216.0;
        }
        double span = spans[(int) (unit[0] * 7)], low = unit[1] < 0.5 ? 0 : -span / 2;
        drag_axis_t fling_axis = { .min = (float) low, .max = (float) (low + span), .step = (float) (steps[(int) (unit[0] * 49) % 7] * span) };
        float from = (float) (low + unit[1] * span), cap = (float) (span * DRAG_FLING_RANGES_PER_S / 1000.0);
        float speed = (unit[2] < 0.5 ? -1.0f : 1.0f) * cap * (float) pow(10, -3 * unit[3]);
        float to = drag_fling_target(&fling_axis, from, speed);
        double distance = fabs((double) to - from), eps = fling_axis.step > 0 ? fling_axis.step / 50.0 : span / 1000.0;
        int32_t length = drag_fling_ms(&fling_axis, from, to);
        if (!(distance > eps)) {
            dormant++;
            continue;
        }
        double exact_length = floor(325.0 * fmin(5.0, fmax(1.0, log(distance / eps))));
        flings++;
        worst_length = fmax(worst_length, fabs(length - exact_length));
        off_by_one += length != (int32_t) exact_length;
        for (int32_t millisecond = 0; millisecond < length; millisecond += 5) {
            double exact = from + ((double) to - from) * (1 - exp(-millisecond / 325.0)) / (1 - exp(-length / 325.0));
            worst_path = fmax(worst_path, fabs(drag_fling_at(from, to, millisecond, length) - exact) / span);
        }
    }
    double worst_shift = 0;   /* a length one ms off, the only way two roundings of tau ln(d / eps) differ: its path moves by */
    for (int32_t length = DRAG_FLING_TAU_MS; length < 5 * DRAG_FLING_TAU_MS; length++) {
        double reach = fmin(0.81, 0.01 * exp(length / 325.0));   /* the distance that runs `length`, in spans, at the coarsest step */
        for (int32_t millisecond = 0; millisecond < length; millisecond += 3)
            worst_shift = fmax(worst_shift, fabs(drag_fling_at(0, 1, millisecond, length) - drag_fling_at(0, 1, millisecond, length + 1)) * reach);
    }
    printf("  (%d flings, %d too short to run: length off by 1 ms in %d, path within %.3g of the span; a length one ms off moves a frame by at most %.3g)\n",
           flings, dormant, off_by_one, worst_path, worst_shift);
    yes(flings > 2500, "the sweep covers thousands of flings");
    yes(worst_length <= 1, "the integer length is within 1 ms of floor(tau ln(d / eps))");
    yes(worst_path < 1e-6, "on its own length every 5th ms of every fling is within a millionth of its span of e^(-t/tau)");
    yes(worst_shift < 1e-4, "a length one ms off moves no frame of a fling by 1e-4 of its span: an eighth of a pixel on 1280 px");
}

static uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static float float_of(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static bool same_float(float got, float want)
{
    return float_bits(got) == float_bits(want) || (got != got && want != want);
}

static uint32_t s_draw_state = 2463534242u;

static uint32_t draw_bits(void)
{
    s_draw_state ^= s_draw_state << 13;
    s_draw_state ^= s_draw_state >> 17;
    s_draw_state ^= s_draw_state << 5;
    return s_draw_state;
}

/* The floats the sweeps try: every 16381st bit pattern of the 2^32, the edges, and a fixed-seed draw. */
static float sweep_float(long index)
{
    static const uint32_t edges[] = { 0x00000000u, 0x80000000u, 0x00000001u, 0x007FFFFFu, 0x00800000u, 0x3EFFFFFFu, 0x3F000000u, 0x3F800000u,
                                      0x43B40000u, 0x43B3FFFFu, 0x43B40001u, 0x4B7FFFFFu, 0x4B800000u, 0x7F7FFFFFu, 0x7F800000u, 0x7FC00000u };
    if (index < 16) return float_of(edges[index]);
    if (index < 16 + 262000) return float_of((uint32_t) ((index - 16) * 16381u));
    return float_of(draw_bits());
}

#define SWEEP_FLOATS (16L + 262000 + 250000)

/* How many of the sweep's x and y `under_test` answers otherwise than fmodf: x against 360, and against a y of every size. */
static long remainder_misses(float (*under_test)(float, float))
{
    long misses = 0;
    for (long index = 0; index < SWEEP_FLOATS; index++) {
        float x = sweep_float(index), y = float_of(draw_bits());
        if (index % 8 == 1) y = float_of((float_bits(x) & 0xFF800000u) - ((draw_bits() % 30) << 23) + (draw_bits() & 0x7FFFFFu));   /* a few binary orders under x */
        if (index % 8 == 2) y = float_of(draw_bits() & 0x00FFFFFFu);   /* subnormal and tiny */
        misses += !same_float(under_test(x, 360.0f), fmodf(x, 360.0f)) + !same_float(under_test(x, y), fmodf(x, y));
    }
    return misses;
}

static float skewed_remainder(float x, float y) { return nextafterf(fixed_remainder_float(x, y), INFINITY); }

static long round_misses(float (*under_test)(float))
{
    long misses = 0;
    for (long index = 0; index < SWEEP_FLOATS; index++) {
        float x = sweep_float(index), halves = (float) (int32_t) (draw_bits() % 4001 - 2000) * 0.5f;
        misses += !same_float(under_test(x), roundf(x)) + !same_float(under_test(halves), roundf(halves)) + !same_float(under_test(halves * 0.01f), roundf(halves * 0.01f));
    }
    return misses;
}

static float skewed_round(float x) { return lumilang_round_float_whole(x + 0.001f); }

/* fx_sin_d() before its fmod went: any whole-step reduction past 2048 degrees through libm. */
static double reference_sine(double degrees)
{
    if (!(degrees > -1e15 && degrees < 1e15)) return 0.0;
    int32_t steps;
    if (degrees > -2048.0 && degrees < 2048.0) {
        steps = lumilang_round_float((float) degrees * FX_STEPS);   // namecheck: ok FX_STEPS: lumilang_math.h's own macro
    } else {
        if (!(degrees > -262144.0 && degrees < 262144.0)) degrees = fmod(degrees, 360.0);
        double scaled = degrees * FX_STEPS;   // namecheck: ok FX_STEPS: lumilang_math.h's own macro
        steps = (int32_t) (scaled + (scaled >= 0.0 ? 0.5 : -0.5));
    }
    return (double) fx_sin_u(steps);
}

static double skewed_sine(double degrees) { return reference_sine(degrees + 1.0 / 8192); }

/* How many of the sweep's angles fx_sin_d() answers other than the libm one did, over floats, whole steps and doubles up to 2^51 degrees. */
static long sine_misses(double (*reference)(double))
{
    long misses = 0;
    for (long index = 0; index < SWEEP_FLOATS; index++) {
        double angle = (double) sweep_float(index);
        if (index % 4 == 1) angle = ((double) (draw_bits() >> 5) / 134217728.0) * ldexp(1.0, (int) (draw_bits() % 52)) * (draw_bits() & 1 ? 1 : -1);
        if (index % 4 == 2) angle = (double) (int32_t) draw_bits() / 4096.0;
        if (index % 4 == 3) angle = (double) draw_bits() * 4294967296.0 / 7.0 + (double) draw_bits();
        double got = fx_sin_d(angle), want = reference(angle);
        misses += memcmp(&got, &want, sizeof got) != 0;
    }
    return misses;
}

/* A camera turn is fmodf(angle, 360) in 1/4096 degrees, rounded, from the float's bits. */
static long turn_misses(int skew)
{
    long misses = 0;
    for (long index = 0; index < SWEEP_FLOATS; index++) {
        float x = sweep_float(index);
        int32_t got = fixed_turn_steps_double((double) x);
        misses += (x != x || isinf(x)) ? got != 0 : got + skew != (int32_t) lroundf(fmodf(x, 360.0f) * (float) FX_STEPS);
    }
    return misses;
}

/* The wrap, fold and snap through the drag's own functions against the libm forms they had. */
static long drag_misses(void)
{
    long misses = 0;
    for (long index = 0; index < SWEEP_FLOATS / 4; index++) {
        float value = sweep_float(index), min = (float) (int32_t) (draw_bits() % 2000) - 1000, span = (float) (draw_bits() % 5000) / 8.0f + 0.125f, step = (draw_bits() & 1) ? 0.0f : (float) (draw_bits() % 100 + 1) / 16.0f;
        drag_axis_t wrapping = { .min = min, .max = min + span, .step = step, .wrap = true };
        float wrapped = fmodf(value, 360.0f), folded = fmodf(value - min, span);
        wrapped = wrapped < 0 ? wrapped + 360.0f : wrapped;
        folded = min + (folded < 0 ? folded + span : folded);
        misses += !same_float(drag_wrap360(value), wrapped) + !same_float(drag_fold(&wrapping, value, true), folded);
        if (step > 0.0f && value > -1e6f && value < 1e6f) {
            float snapped = min + roundf((value - min) / step) * step, kept = (float) (min + (double) roundf((value - min) / step) * step);
            float offset = fmodf(kept - min, span), landed = min + (offset < 0 ? offset + span : offset);
            misses += !same_float(drag_fling_target(&wrapping, value, 0.0f), snapped) + !same_float((float) drag_snap(&wrapping, value), landed);
        }
    }
    return misses;
}

/* The integer fmodf, roundf and turn are libm's bit for bit; each sweep is shown able to fail by a skewed copy. @req UI-57 @req UI-42 */
static void exact_remainder_and_round(void)
{
    long remainder = remainder_misses(fixed_remainder_float), rounding = round_misses(lumilang_round_float_whole);
    long sine = sine_misses(reference_sine), turn = turn_misses(0), drags = drag_misses();
    printf("  (%ld floats each: fmodf %ld, roundf %ld, fx_sin_d %ld, camera turn %ld, drag wrap/fold/snap %ld differ)\n", SWEEP_FLOATS, remainder, rounding, sine, turn, drags);
    yes(remainder == 0, "the integer remainder is fmodf's, bit for bit, for x against 360 and against any y");
    yes(rounding == 0, "the integer rounding is roundf's, bit for bit, zero signs and NaN included");
    yes(sine == 0, "fx_sin_d() past 2048 degrees answers as it did through fmod, to the bit");
    yes(turn == 0, "a camera's turn is lroundf(fmodf(angle, 360) x 4096), NaN and infinity reading 0");
    yes(drags == 0, "drag_wrap360, drag_fold and a snap equal the libm forms they had");
    yes(remainder_misses(skewed_remainder) > 1000, "the remainder sweep fails on a result one ulp off");
    yes(round_misses(skewed_round) > 1000, "the rounding sweep fails on an input a thousandth high");
    yes(sine_misses(skewed_sine) > 1000, "the sine sweep fails on an angle an eighth step off");
    yes(turn_misses(1) > 1000, "the turn sweep fails on a step off by one");
}

/* The polar read as it was before the integer one, verbatim in single precision: the oracle the integer read is held to. */
static float reference_arctangent(float ratio)
{
    float base = 0.0f;
    if (ratio > 0.41421356f) {
        base = 0.78539816f;
        ratio = (ratio - 1.0f) / (ratio + 1.0f);
    }
    float square = ratio * ratio;
    return base + (((8.05374449538e-2f * square - 1.38776856032e-1f) * square + 1.99777106478e-1f) * square - 3.33329491539e-1f) * square * ratio + ratio;
}

static float reference_angle(float down, float across)
{
    float up = fabsf(down), side = fabsf(across), larger = up > side ? up : side, smaller = up > side ? side : up;
    if (!(larger > 0.0f)) return 0.0f;
    float degrees = reference_arctangent(smaller / larger) * 57.2957795f;
    if (up > side) degrees = 90.0f - degrees;
    if (across < 0.0f) degrees = 180.0f - degrees;
    return drag_wrap360(down < 0.0f ? -degrees : degrees);
}

static float reference_radius(float across, float down, float diameter)
{
    return sqrtf(across * across + down * down) * 100.0f / diameter;
}

/* The turn between two angles in degrees, either side of 360. */
static double apart(double first, double second)
{
    double gap = fabs(first - second);
    return gap < 180 ? gap : 360 - gap;
}

/* Whether the offset (across, down) half px out on a knob `diameter` px across reads outside its bounds: 1.7e-5 degrees, and 6.1e-8 of the radius and of rho, from exact; 3.1e-5, 2.3e-7 and 3e-7 from the float read it replaced. `skew_*` bends the read, so a sweep can be seen to fail. */
static int polar_miss(int32_t across, int32_t down, int32_t diameter, double skew_angle, double skew_radius)
{
    float radius, rho;
    int32_t box = diameter + 13, pad = diameter / 7 + 1;
    drag_reach(across, down, diameter, box, pad, &radius, &rho);
    double angle = (double) drag_angle(across, down) + skew_angle, exact_angle = across || down ? atan2(down, across) * 180 / PI : 0;
    if (exact_angle < 0) exact_angle += 360;
    double distance = sqrt((double) across * across + (double) down * down), exact_radius = distance * 50 / diameter, bent = radius * (1 + skew_radius);
    double exact_touch = (distance - 2.0 * pad) / box, weight = 1 + fabs(exact_touch);
    double old_angle = reference_angle(down / 2.0f, across / 2.0f), old_radius = reference_radius(across / 2.0f, down / 2.0f, (float) diameter);
    double old_touch = (old_radius / 50.0f * diameter - 2.0f * pad) / box;
    return apart(angle, exact_angle) > 1.7e-5 || apart(angle, old_angle) > 3.1e-5
           || fabs(bent - exact_radius) > 6.1e-8 * exact_radius || fabs(bent - old_radius) > 2.3e-7 * exact_radius
           || fabs(rho - exact_touch) > 6.1e-8 * weight || fabs(rho - old_touch) > 3e-7 * weight;
}

/* Every offset within `span` half px of the centre, `random` more out to 4095 (2047 px), and every axis and diagonal point, each on a few diameters. */
static long polar_misses(int span, long random, double skew_angle, double skew_radius)
{
    static const int32_t DIAMETERS[] = { 1, 2, 71, 100, 192, 240, 480, 1279 };
    long misses = 0, turn = 0;
    for (int32_t across = -span; across <= span; across++)
        for (int32_t down = -span; down <= span; down++) misses += polar_miss(across, down, DIAMETERS[turn++ % 8], skew_angle, skew_radius);
    uint64_t seed = 88172645463325252ull;
    for (long sample = 0; sample < random; sample++) {
        seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
        misses += polar_miss((int32_t) (seed >> 40 & 0x1FFF) - 4096, (int32_t) (seed >> 20 & 0x1FFF) - 4096, DIAMETERS[turn++ % 8], skew_angle, skew_radius);
    }
    for (int32_t offset = 1; offset <= 4095; offset++)
        for (int sign = -1; sign <= 1; sign += 2) {
            const int32_t points[4][2] = { { sign * offset, 0 }, { 0, sign * offset }, { sign * offset, offset }, { sign * offset, -offset } };
            for (int point = 0; point < 4; point++) misses += polar_miss(points[point][0], points[point][1], DIAMETERS[turn++ % 8], skew_angle, skew_radius);
        }
    return misses;
}

static void polar_in_integers(void)
{
    yes(polar_misses(255, 1000000, 0, 0) == 0, "the integer polar read is within 1.7e-5 degrees and 6.1e-8 of the exact one, and 3.1e-5 degrees and 2.3e-7 (rho 3e-7) of the float it replaced");
    yes(polar_misses(40, 0, 1e-4, 0) > 0, "an angle 1e-4 degrees off fails that sweep");
    yes(polar_misses(40, 0, 0, 1e-6) > 0, "and a radius a millionth high");
    float radius, rho;
    drag_reach(120, 160, 250, 250, 0, &radius, &rho);
    yes(radius == 40.0f, "a 3-4-5 offset on a 250 px knob is exactly 40 out: a square root that is whole is read whole");
    drag_reach(0, 0, 192, 192, 6, &radius, &rho);
    chk(rho, -12.0 / 192, "at the centre rho is minus the pad's two sides, to a float's precision");
    chk(drag_angle(-5, 0), 180, "an offset along an axis is its angle exactly");
    chk(drag_angle(0, 7), 90, "down is 90");
    chk(drag_angle(0, 0), 0, "and no offset reads 0");
}

/* A part reads only what it uses: the others stay 0, and what it reads is what a read of every kind gives. */
static void polar_parts(void)
{
    drag_box_t box = { 24, 24, 215, 215 };
    drag_pt_t all = drag_coordinates(box, 150, 80, DRAG_PART(DRAG_X) | DRAG_PART(DRAG_Y) | DRAG_PART(DRAG_ANGLE) | DRAG_PART(DRAG_RADIUS), 192, 6);
    drag_pt_t slider = drag_coordinates(box, 150, 80, DRAG_PART(DRAG_X), 192, 6);
    drag_pt_t turn = drag_coordinates(box, 150, 80, DRAG_PART(DRAG_ANGLE), 192, 6);
    drag_pt_t ring = drag_coordinates(box, 150, 80, DRAG_PART(DRAG_RADIUS), 192, 6);
    yes(all.c[DRAG_X] == (150 - 24) * 100.0f / 192.0f && all.c[DRAG_Y] == (80 - 24) * 100.0f / 192.0f, "a linear coordinate is its px share of the box, in single precision as before");
    yes(slider.c[DRAG_X] == all.c[DRAG_X] && !slider.c[DRAG_Y] && !slider.c[DRAG_ANGLE] && !slider.c[DRAG_RADIUS] && !slider.rho, "a slider's read leaves the polar fields unread");
    yes(turn.c[DRAG_ANGLE] == all.c[DRAG_ANGLE] && turn.c[DRAG_RADIUS] == all.c[DRAG_RADIUS] && turn.rho == all.rho && turn.diam == 192 && turn.cy == 120 && !turn.c[DRAG_X],
        "a knob's read is its angle, radius, rho, diameter and centre height");
    yes(ring.c[DRAG_RADIUS] == all.c[DRAG_RADIUS] && !ring.c[DRAG_ANGLE] && !ring.rho, "a radius part reads the radius alone");
}

static int64_t rounded_reference(int64_t numerator, int64_t divisor)
{
    int64_t quotient = numerator / divisor, remainder = numerator % divisor;
    if (2 * (remainder < 0 ? -remainder : remainder) >= divisor) quotient += numerator < 0 ? -1 : 1;
    return quotient;
}

static void placement_rounds_exactly(void)
{
    static const int32_t sides[] = { 0, 1, 2, 3, 99, 100, 319, 320, 480, 1375, 2625, 4095, 4096, 63999, 64000,
                                     64001, 100000, 1 << 20, 1 << 29 };
    long wrong = 0, ties = 0;
    for (int32_t units = 0; units <= 65535; units++) {
        int32_t from_centre = units - 32000;
        for (int32_t side = -64; side <= 64; side++)
            wrong += lumim_scale_rounded(from_centre, side, 64000) != rounded_reference((int64_t) from_centre * side, 64000);
        for (unsigned k = 0; k < sizeof sides / sizeof sides[0]; k++)
            for (int sign = -1; sign <= 1; sign += 2) {
                int64_t product = (int64_t) from_centre * sides[k] * sign;
                ties += product % 64000 == 32000 || product % 64000 == -32000;
                wrong += lumim_scale_rounded(from_centre, sides[k] * sign, 64000) != rounded_reference(product, 64000);
            }
    }
    near(wrong, 0, "an `at` offset is (units - 50%) x side / 100%, rounded half away, for every unit and side");
    near(ties > 0, 1, "and the sides tried put some offsets on an exact half");
    near(lumim_scale_rounded(2048 - 32000, 1375, 64000), -644, "3.2% of a 1375 px box is -643.5 px from its centre: -644");
    near(lumim_scale_rounded(61952 - 32000, 1375, 64000), 644, "and 96.8% is +643.5 px: 644");
    near(lumim_scale_rounded(0 - 32000, 4096, 64000), -2048, "0% of 4096 px is the box's left edge");
    near(lumim_scale_rounded(65535 - 32000, -(1 << 29), 64000), (long) rounded_reference((int64_t) 33535 * -(1 << 29), 64000),
          "the largest unit on the largest side stays exact");
    near(lumim_divide_rounded(32000, 64000), 1, "a half rounds up");
    near(lumim_divide_rounded(-32000, 64000), -1, "a negative half rounds down");
    near(lumim_divide_rounded(31999, 64000), 0, "under a half rounds to zero");
    near(lumim_divide_rounded(-31999, 64000), 0, "and from below as well");

    wrong = 0;
    for (int32_t share = -32768; share <= 32767; share++)
        for (unsigned k = 0; k < sizeof sides / sizeof sides[0] - 2; k++)
            for (int sign = -1; sign <= 1; sign += 2)
                wrong += lumim_scale_rounded(share, sides[k] * sign, 10000)
                         != rounded_reference((int64_t) share * sides[k] * sign, 10000);
    near(wrong, 0, "a bound `%` size's hundredths of a percent of its box round half away, for every share");

    wrong = 0;
    long slack = 0;
    for (uint32_t dpi = 60; dpi <= 700; dpi++)
        for (uint32_t milli = 0; milli <= 25400 + 100; milli++) {   /* every remainder of milli x dpi by 25400 */
            uint64_t scaled = (uint64_t) milli * dpi, down = scaled / 25400;
            uint64_t want = 20 * (scaled - down * 25400) > 25400 ? down + 1 : down;
            slack += scaled % 25400 == 1270;
            wrong += lumim_millimetres_px(milli, dpi) != want;
        }
    uint32_t largest = 4096u * 25400u / 60u;   /* mm_milli_px()'s bound at the lowest dpi: 4096 px */
    wrong += lumim_millimetres_px(largest, 60) != (uint32_t) ((uint64_t) largest * 60 / 25400 + ((uint64_t) largest * 60 % 25400 > 1270));
    near(wrong, 0, "millimetres round up past 1/20 px, exactly, at every dpi a panel may state");
    near(slack > 0, 1, "and some lengths land on the slack itself, which stays down");

}

/* The two-word products against a 64-bit reference; the misses each helper had. */
enum { WIDE, HALVES, SIGNED, SIGNED_HALVES, FLOOR, ROUND, CROSS, CROSS_SIGN, PRODUCT_HELPERS };
static long product_misses[PRODUCT_HELPERS];

static uint64_t two_words(uint32_t high, uint32_t low) { return (uint64_t) high << 32 | low; }

static void product_pair(uint32_t first, uint32_t second, unsigned shift)
{
    uint64_t unsigned_product = (uint64_t) first * second;
    int64_t signed_product = (int64_t) (int32_t) first * (int32_t) second;
    uint32_t high, low;
    fixed_multiply_wide(first, second, &high, &low);
    product_misses[WIDE] += two_words(high, low) != unsigned_product;
    fixed_product_halves(first, second, &high, &low);
    product_misses[HALVES] += two_words(high, low) != unsigned_product;
    fixed_signed_product_halves((int32_t) first, (int32_t) second, &high, &low);
    product_misses[SIGNED_HALVES] += two_words(high, low) != (uint64_t) signed_product;
    fixed_multiply_signed((int32_t) first, (int32_t) second, &high, &low);
    product_misses[SIGNED] += two_words(high, low) != (uint64_t) signed_product;
    product_misses[FLOOR] += fixed_wide_floor(high, low, shift) != (int32_t) (uint32_t) (signed_product >> shift);
    product_misses[ROUND] += fixed_multiply_round((int32_t) first, (int32_t) second, shift)
                             != (int32_t) (uint32_t) ((signed_product + ((int64_t) 1 << (shift - 1))) >> shift);
}

static void product_cross(int32_t first, int32_t second, int32_t third, int32_t fourth)
{
    int64_t want = (int64_t) first * second - (int64_t) third * fourth;
    uint32_t high, low;
    fixed_cross_wide(first, second, third, fourth, &high, &low);
    product_misses[CROSS] += two_words(high, low) != (uint64_t) want;
    product_misses[CROSS_SIGN] += fixed_cross_sign(first, second, third, fourth) != (want > 0) - (want < 0);
}

/* xorshift32, cut to a random width and sign: carries across the 16-bit halves and small factors both come up. */
static uint32_t random_factor(void)
{
    static uint32_t state = 2463534242u;
    uint32_t words[3];
    for (int word = 0; word < 3; word++) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        words[word] = state;
    }
    uint32_t factor = words[0] >> (words[1] % 32);
    return words[2] & 1 ? 0u - factor : factor;
}

static void wide_products_are_exact(void)
{
    static const uint32_t edges[] = { 0, 1, 2, 3, 0x7FFFu, 0x8000u, 0xFFFFu, 0x10000u, 0x10001u, 0x8000FFFFu, 0x7FFF8000u,
                                      0xFFFF0000u, 0x12345678u, 0xDEADBEEFu, 0x7FFFFFFFu, 0x80000000u, 0x80000001u,
                                      0xFFFFFFFEu, 0xFFFFFFFFu };
    enum { EDGES = sizeof edges / sizeof edges[0] };
    for (unsigned first = 0; first < EDGES; first++)
        for (unsigned second = 0; second < EDGES; second++) {
            for (unsigned shift = 1; shift <= 32; shift++) product_pair(edges[first], edges[second], shift);
            for (unsigned third = 0; third < EDGES; third++)
                for (unsigned fourth = 0; fourth < EDGES; fourth++)
                    product_cross((int32_t) edges[first], (int32_t) edges[second], (int32_t) edges[third], (int32_t) edges[fourth]);
        }
    for (long draw = 0; draw < 1000000; draw++) {
        uint32_t first = random_factor(), second = random_factor();
        product_pair(first, second, 1 + (first ^ second) % 32);
        product_cross((int32_t) first, (int32_t) second, (int32_t) random_factor(), (int32_t) random_factor());
    }
    near(product_misses[WIDE], 0, "a x b in two words is exact on this ISA's core, every edge pair and a million random");
    near(product_misses[HALVES], 0, "and from four 16-bit products, the core of an ISA without a high multiply");
    near(product_misses[SIGNED], 0, "a signed product in two words is exact on this ISA's core");
    near(product_misses[SIGNED_HALVES], 0, "and from the unsigned halves, each negative factor's partner taken off");
    near(product_misses[FLOOR], 0, "a two-word value shifted 1..32 and floored keeps its low 32 bits");
    near(product_misses[ROUND], 0, "a product over 2^shift rounds half up, for every shift 1..32");
    near(product_misses[CROSS], 0, "a x b - c x d is exact in two words, every edge quadruple");
    near(product_misses[CROSS_SIGN], 0, "and its sign is -1, 0 or 1 as the exact value's");
}

/* The int64 form double_steps() had, held to int32 as its callers hold it: the reference. */
static int32_t reference_steps(double value, unsigned shift)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    int exponent = (int) (bits >> 52 & 0x7FFu) - 1023 + (int) shift;
    bool negative = bits >> 63;
    if (exponent >= 62) return exponent - (int) shift == 1024 && (bits << 12) ? 0 : negative ? INT32_MIN : INT32_MAX;
    if (exponent < -2) return 0;
    uint64_t mantissa = (bits & 0xFFFFFFFFFFFFFull) | 1ull << 52, raw;
    int drop = 52 - exponent;
    if (drop <= 0) {
        raw = mantissa << -drop;
    } else {
        uint64_t half = (uint64_t) 1 << (drop - 1), rest = mantissa & ((half << 1) - 1);
        raw = mantissa >> drop;
        raw += rest > half || (rest == half && (raw & 1));
    }
    int64_t steps = negative ? -(int64_t) raw : (int64_t) raw;
    return steps < INT32_MIN ? INT32_MIN : steps > INT32_MAX ? INT32_MAX : (int32_t) steps;
}

/* lv_map() with its product in 64 bits, as native_value_map() had it: the reference. */
static int32_t reference_map(int32_t value, int32_t in_min, int32_t in_max, int32_t out_min, int32_t out_max)
{
    if (in_max == in_min) return out_min;
    bool rising = in_max > in_min;
    if (rising ? value >= in_max : value <= in_max) return out_max;
    if (rising ? value <= in_min : value >= in_min) return out_min;
    return (int32_t) (((int64_t) value - in_min) * ((int64_t) out_max - out_min) / ((int64_t) in_max - in_min) + out_min);
}

/* A value in +-2^30, the reach of a bound range's ends: a random factor cut to 31 bits, or an edge. */
static int32_t bound_draw(void)
{
    static const int32_t edges[] = { 0, 1, -1, 2, 359, 360, 0x7FFF, -0x8000, (1 << 29) - 1, -(1 << 29) + 1, (1 << 30) - 1, -(1 << 30) + 1 };
    uint32_t pick = draw_bits();
    return pick % 4 ? (int32_t) random_factor() / 2 : edges[pick / 4 % (sizeof edges / sizeof edges[0])];
}

static void double_steps_and_value_map_are_exact(void)
{
    static const uint64_t edges[] = { 0, 0x8000000000000000ull, 1, 0x000FFFFFFFFFFFFFull, 0x0010000000000000ull, 0x3FD0000000000000ull,
                                      0x3FDFFFFFFFFFFFFFull, 0x3FE0000000000000ull, 0x3FE0000000000001ull, 0x3FF8000000000000ull,
                                      0x4004000000000000ull, 0x41DFFFFFFFC00000ull, 0x41DFFFFFFFE00000ull, 0x41DFFFFFFFFFFFFFull,
                                      0x41E0000000000000ull, 0xC1E0000000000000ull, 0xC1E0000000000001ull, 0x43E0000000000000ull,
                                      0x7FEFFFFFFFFFFFFFull, 0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull,
                                      0x7FF0000000000001ull };
    long misses = 0, rounded = 0, saturated = 0;
    for (long draw = 0; draw < 3000000; draw++) {
        uint64_t bits;
        unsigned shift = (unsigned) (draw % 32);
        if (draw < (long) (sizeof edges / sizeof edges[0]) * 32) {
            bits = edges[draw / 32];
        } else if (draw % 3) {   /* a step count and a fraction near it: halves and their neighbours */
            double near_step = ((double) (int32_t) draw_bits() / (double) (1u << (draw_bits() % 32)) + (draw_bits() % 5) * 0.25) / (double) (1u << shift);
            memcpy(&bits, &near_step, sizeof bits);
            bits += (uint64_t) (int) (draw_bits() % 5) - 2;
        } else {
            bits = (uint64_t) draw_bits() << 32 | draw_bits();
        }
        double value;
        memcpy(&value, &bits, sizeof value);
        int32_t got = double_steps(value, shift), want = reference_steps(value, shift);
        misses += got != want;
        rounded += got != 0 && got != INT32_MIN && got != INT32_MAX;
        saturated += got == INT32_MIN || got == INT32_MAX;
    }
    near(misses, 0, "a double in steps of 2^-shift from its 32-bit words is the 64-bit form's, held to int32: every shift 0..31");
    near(rounded > 1000000 && saturated > 100000, 1, "and the draws round in range and saturate past it");
    misses = 0;
    for (long draw = 0; draw < 3000000; draw++) {
        int32_t in_min = bound_draw(), in_max = bound_draw(), out_min = bound_draw(), out_max = bound_draw(), value = bound_draw();
        if (draw % 2) value = in_min + (int32_t) ((int64_t) (in_max - (int64_t) in_min) * (draw_bits() % 1024) / 1024);
        misses += native_value_map(value, in_min, in_max, out_min, out_max) != reference_map(value, in_min, in_max, out_min, out_max);
    }
    near(misses, 0, "a value mapped between ranges with ends in +-2^30 is the 64-bit product's, exactly, three million draws");
}

int main(int nargs, const char *argv[])
{
    linear();
    polar();
    relative();
    zones();
    slop();
    grab();
    snapping();
    weight();
    inside();
    vertical();
    narrow_fader();
    blend();
    fling();
    fling_accuracy();
    exact_remainder_and_round();
    polar_in_integers();
    polar_parts();
    placement_rounds_exactly();
    wide_products_are_exact();
    double_steps_and_value_map_are_exact();
    /* every argument is a display height in px, a shipped board's (test_drag_boards.py passes them) */
    for (int i = 1; i < nargs; i++) {
        double h = 0;
        if (sscanf(argv[i], "%lf", &h) != 1 || !(h >= 1 && h <= MAXPT - 2)) {
            printf("  FAIL  display height '%s' is not 1..%d px\n", argv[i], MAXPT - 2);
            return 1;
        }
        sweep(h);
    }
    if (nargs < 2) sweep(240);
    printf("UI-57 drag maths: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
