/* @req UI-50
 *
 * Where a turned, polar or plain line point lands, against a double-precision reference: the float path (an FPU's)
 * and the integer one (LUMILANG_LINE_Q16, an esp32c3's, #3409) each within 1 px of it, and off it by 1 px only at a
 * rounding tie's width. test_lumilang_line_points.py builds this file twice, once with each.
 *
 *     python3 panel/test/test_lumilang_line_points.py
 */
#include <math.h>
#include <stdlib.h>

#include "lumilang_test_util.h"
#include "luminode.h"

#ifndef LUMILANG_LINE_Q16
#define LUMILANG_LINE_Q16 0
#endif

#define BOX_W 200
#define BOX_H 120
#define POINTS 12

typedef struct { double x, y; } ref_t;

static long s_points, s_off_by_one;

/* How near a rounding tie a coordinate may sit and still round 1 px over: the table trig both paths share is within
 * ~0.01 px of cos() and sin() at these radii. */
#define TIE_PX 0.02

/* round() as the renderer rounds, halves away from zero. */
static long round_away(double v) { return v < 0 ? -(long) floor(-v + 0.5) : (long) floor(v + 0.5); }

/* The reference: percent of the box, a polar point from its centre, the whole turned about that centre. */
static ref_t reference(double a, double b, bool polar, double turn)
{
    const double rad = M_PI / 180.0, cx = BOX_W / 2.0, cy = BOX_H / 2.0;
    ref_t p = polar ? (ref_t) { (50.0 + a * cos(b * rad)) * BOX_W / 100.0, (50.0 + a * sin(b * rad)) * BOX_H / 100.0 }
                    : (ref_t) { a * BOX_W / 100.0, b * BOX_H / 100.0 };
    double dx = p.x - cx, dy = p.y - cy, c = cos(turn * rad), s = sin(turn * rad);
    return (ref_t) { cx + dx * c - dy * s, cy + dx * s + dy * c };
}

/* One point drawn at (`x`, `y`) where the reference puts `want`: within 1 px, and 1 px only near a tie. */
static bool point_holds(long x, long y, ref_t want, char *why, size_t size)
{
    s_points++;
    long rx = round_away(want.x), ry = round_away(want.y);
    long ex = labs(x - rx), ey = labs(y - ry);
    if (!ex && !ey) return true;
    s_off_by_one++;
    double tie_x = fabs(fabs(want.x - floor(want.x)) - 0.5), tie_y = fabs(fabs(want.y - floor(want.y)) - 0.5);
    if (ex <= 1 && ey <= 1 && (!ex || tie_x < TIE_PX) && (!ey || tie_y < TIE_PX)) return true;
    snprintf(why, size, "drawn (%ld,%ld), the reference (%.4f,%.4f)", x, y, want.x, want.y);
    return false;
}

/* A `line` of POINTS points turned by `turn`: polar ({radius, angle}) or plain ([x, y]) ones, packed or not. */
static bool line_holds(double turn, bool polar, bool packed, uint32_t seed, char *why, size_t size)
{
    char doc[2048];
    double a[POINTS], b[POINTS];
    int at = snprintf(doc, sizeof doc,
                      "{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\",\"width\":%d,\"height\":%d,"
                      "\"rotate\":%.4f,\"points\":[", BOX_W, BOX_H, turn);
    for (int k = 0; k < POINTS; k++) {
        seed = seed * 1664525u + 1013904223u;
        a[k] = polar ? (seed >> 8) % 5001u / 100.0 : (seed >> 8) % 10001u / 100.0;
        seed = seed * 1664525u + 1013904223u;
        b[k] = polar ? (seed >> 8) % 360001u / 1000.0 - 180.0 : (seed >> 8) % 10001u / 100.0;
        const char *form = polar ? "%s{\"radius\":%.2f,\"angle\":%.3f}" : "%s[%.2f,%.2f]";
        at += snprintf(doc + at, sizeof doc - (size_t) at, form, k ? "," : "", a[k], b[k]);
    }
    snprintf(doc + at, sizeof doc - (size_t) at, "]}}");
    luminode_pack_points = packed;
    lumilang_report_t report;
    (void) render(doc, NULL, &report);
    luminode_pack_points = false;
    lv_obj_t *line = by_id(lv_screen_active(), "ln");
    if (!line) {
        snprintf(why, size, "the line did not build: %.80s", doc);
        return false;
    }
    lvmock_fire_draw(line);
    if (lvmock_line_draws() != POINTS - 1) {
        snprintf(why, size, "%d segments drawn, not %d", lvmock_line_draws(), POINTS - 1);
        return false;
    }
    for (int k = 0; k < POINTS; k++) {
        const lv_draw_line_dsc_t *segment = lvmock_line_draw(k < POINTS - 1 ? k : k - 1);
        lv_point_precise_t got = k < POINTS - 1 ? segment->p1 : segment->p2;
        if (!point_holds((long) got.x, (long) got.y, reference(a[k], b[k], polar, turn), why, size)) return false;
    }
    return true;
}

static void points_land_within_a_pixel(void)
{
    world();
    (void) rebuilt;   /* the harness's, unused here */
    char why[160] = "";
    bool held = true;
    uint32_t seed = 0x3409u;
    for (int step = 0; step < 240 && held; step++) {
        double turn = step * 1.5 + step % 7 * 0.0137 - 180.0;   /* whole, half and odd fractions of a degree */
        seed = seed * 1664525u + 1013904223u;
        held = line_holds(turn, true, false, seed, why, sizeof why)
            && line_holds(turn, false, false, seed, why, sizeof why)
            && line_holds(turn, false, true, seed, why, sizeof why);
    }
    start(LUMILANG_LINE_Q16 ? "Q16: turned, polar and plain points land within 1 px of a reference, 1 px only at a tie"
                         : "float: turned, polar and plain points land within 1 px of a reference, 1 px only at a tie");
    if (!held) broke("%s", why);
    else passed();
    printf("        %ld points, %ld a pixel off at a tie\n", s_points, s_off_by_one);
}

RUN_ALL(points_land_within_a_pixel)
