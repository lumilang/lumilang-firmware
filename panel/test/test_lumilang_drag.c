/* A drag's arithmetic, asked directly: position to value, the gesture range
 * against the value range, wrap and accumulate, relative travel, the step a
 * release snaps to, and where the finger is read: the slop, the dead zone
 * and the grab area; and a knob's blend of turn and height by the finger's distance
 * from it (#1268). @req UI-57 @req UI-68
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -o test_lumilang_drag test_lumilang_drag.c -I../main -lm && ./test_lumilang_drag
 */
#include <stdio.h>

#include "lumilang_drag_math.h"
#include "lumilang_zone_math.h"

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
    lvl.reverse = true;   /* direction: to_top */
    near(drag_absolute(&lvl, 20), 80, "a level growing to_top reads 80 a fifth of the way down");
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
    float r, a;
    drag_polar(0, -40, 100, &r, &a);
    near(r, 40, "a point above the centre is 40 out");
    near(a, 270, "at twelve o'clock, 270 degrees");
    drag_polar(30, 30, 100, &r, &a);
    near(a, 45, "equal px offsets are 45 degrees, however wide the box: the angle is the finger's, not the box's");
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
    near(drag_land(&ccw, 135), 30, "counter_clockwise puts max at min_angle");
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
typedef struct { bool rel, rev; } how_t;   /* relative or absolute; counter_clockwise or not */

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

/* Sample `s` of `path` as the drag reads it: radius and angle about the knob's centre. */
static void read_at(geom_t g, int s, double *r, double *ang)
{
    float fr, fa;
    drag_polar((float) path[s].dx, (float) path[s].dy, (float) g.d, &fr, &fa);
    *r = fr;
    *ang = fa;
}

/* `path[0..n)` stepped as the renderer does, into `val`: a turn by its angle, a rise by its height. */
static void run(const drag_axis_t *a, bool relative, geom_t g, int n, double value)
{
    double r, ang;
    read_at(g, 0, &r, &ang);
    double prev = ang, py_prev = g.cy + path[0].dy;
    value = drag_angle_step(a, relative, true, r, value, ang, 0);   /* the press: an absolute knob lands */
    val[0] = drag_written(a, relative, value);
    bool dead = r < a->min_radius;
    for (int s = 1; s < n; s++) {
        read_at(g, s, &r, &ang);
        double py = g.cy + path[s].dy;
        value = drag_angle_step(a, relative, dead, r, value, ang,
                                drag_blend(a, drag_rho(r, g.d, g.d, g.pad), drag_turn(prev, ang), py_prev - py, g.d, g.cy, g.h));
        dead = r < a->min_radius;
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
    near(drag_slop(5, 5, 12, 12, -1), DRAG_WAIT, "below the slop the press waits: a tap");
    near(drag_slop(13, 2, 12, 12, DRAG_X), DRAG_TAKE, "past it along a slider's axis the drag takes it");
    near(drag_slop(2, 13, 12, 12, DRAG_X), DRAG_YIELD, "across a horizontal slider's axis it goes to the scroll");
    near(drag_slop(13, 2, 12, 12, DRAG_Y), DRAG_YIELD, "and across a vertical one's");
    near(drag_slop(2, 13, 12, 12, -1), DRAG_TAKE, "a 2-D or polar drag takes any direction");
    near(drag_slop(0, 0, 0, 0, DRAG_X), DRAG_TAKE, "slop 0: the first move drags");
    zone_pad_t track = zone_pad_axes(300, 18, 42, 42), wide = zone_pad_axes(300, 42, 42, 42);
    yes(track.x == 12 && track.y == 12, "a 3 mm track's grab area grows 2 mm each side, to 7 mm");
    yes(wide.x == 0 && wide.y == 0, "a 7 mm one needs no pad");
}

/* The key padded 9 px whose grab area holds (x, y) with the nearest centre, as zone_walk() picks; -1 none. */
static int pick(const zone_box_t *k, int n, int32_t x, int32_t y)
{
    int best = -1;
    int64_t d2 = INT64_MAX;
    for (int i = 0; i < n; i++)
        if (zone_holds(k[i], (zone_pad_t) { 9, 9 }, x, y) && zone_d2(k[i], x, y) < d2) best = i, d2 = zone_d2(k[i], x, y);
    return best;
}

/* Grab areas: three 24 px keys, two in one row 12 px apart and one below. @req UI-64 */
static void grab(void)
{
    const zone_box_t k[] = { { 0, 0, 23, 23 }, { 36, 0, 59, 23 }, { 0, 36, 23, 59 } };
    near(zone_holds(k[0], (zone_pad_t) { 9, 9 }, -6, 12), 1, "a key padded 9 px holds a point 6 px off its box");
    near(zone_holds(k[0], (zone_pad_t) { 0, 0 }, -6, 12), 0, "and without a pad does not");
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
    float c[4], diam, cy;
    drag_coords(area, px, py, 1.0f, c, &diam, &cy);
    return c[which];
}

/* A pixel aspect of 0.95 (168.66 x 177.37 dpi): 7 mm is 47 px across and 49 down; a 30 mm knob is 200 x 190 px. @req HW-95 */
static void pixels_that_are_not_square(void)
{
    zone_pad_t dot = zone_pad_axes(2, 2, 47, 49), line = zone_pad_axes(7, 300, 47, 49);
    yes(2 + 2 * dot.x >= 47 && 2 + 2 * dot.x <= 48 && 2 + 2 * dot.y >= 49 && 2 + 2 * dot.y <= 50, "a 2 px dot's grab area reaches 7 mm on both axes: 47 px across, 49 down");
    yes(line.x == 20 && line.y == 21, "a 1 mm wide line grows 3 mm a side: 20 px across, 21 down");
    near(drag_slop(0, 41, 40, 42, -1), DRAG_WAIT, "41 px down is inside a slop of 40 px across and 42 down");
    near(drag_slop(41, 0, 40, 42, -1), DRAG_TAKE, "41 px across is past it");
    near(drag_slop(30, 31, 40, 42, DRAG_X), DRAG_TAKE, "30 px across and 31 down runs along a slider in millimetres");
    drag_box_t knob_box = { 0, 0, 199, 189 };
    float pointer[4], diameter, centre_y, aspect = 200.0f / 190.0f;
    drag_coords(knob_box, 200, 95, aspect, pointer, &diameter, &centre_y);
    float side = pointer[DRAG_RADIUS];
    drag_coords(knob_box, 100, 0, aspect, pointer, &diameter, &centre_y);
    yes(fabsf(side - 50) < 0.5f && fabsf(pointer[DRAG_RADIUS] - 50) < 0.5f, "a 200 x 190 px knob's rim is radius 50 across and down");
    drag_coords(knob_box, 171, 28, aspect, pointer, &diameter, &centre_y);
    yes(fabsf(pointer[DRAG_ANGLE] - 315) < 0.5f && fabsf(pointer[DRAG_RADIUS] - 50) < 0.5f, "and 45 degrees up its rim is 315 degrees, radius 50");
}

/* A fader's value with the pointer at row `py`: 11 wide, `bh` tall at the origin, `pad` on every side (audio_mixer on 320x240: 16 padded), -60..10 to_top. */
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
        bool up = (dir > 0) != m.rev;   /* clockwise raises a knob, unless counter_clockwise */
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
    float to = drag_fling_target(&a, 200, 1.0f), ms = drag_fling_ms(&a, 200, to), last = 200, prev_d = 1e9f;
    bool shrinks = true;
    for (float t = 33; t < ms; t += 33) {
        float x = drag_fling_at(200, to, t, ms), d = x - last;
        shrinks &= d > 0.0f && d < prev_d;
        prev_d = d;
        last = x;
    }
    yes(shrinks, "every frame of a fling moves less than the one before, and never back");
    yes(to - last < 0.001f * (to - 200) + 0.05f && to - last < prev_d, "the last step onto the target is smaller still: no stop");
    yes(fabsf((drag_fling_at(200, to, 0.01f, ms) - 200) / 0.01f / ((to - 200) / DRAG_FLING_TAU_MS) - 1) < 0.01f, "it starts at the speed that lands on the step, within 1 %");
    yes(ms >= DRAG_FLING_TAU_MS && ms <= 5 * DRAG_FLING_TAU_MS, "and runs one to five tau");
    chk(drag_fling_ms(&a, 200, 200), 0, "no distance, no fling");
    chk(drag_fling_at(200, to, ms, ms), to, "and it ends on the step");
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
    pixels_that_are_not_square();
    blend();
    fling();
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
