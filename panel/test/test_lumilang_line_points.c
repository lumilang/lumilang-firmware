/* @req UI-50
 *
 * Where a turned, polar or plain line point lands, against a double-precision reference: the integer path every chip
 * takes (#3409) within 1 px of it, and off it by 1 px only at a rounding tie's width.
 *
 *     python3 panel/test/test_lumilang_line_points.py
 */
#include <math.h>
#include <stdlib.h>

#include "lumilang_imath.h"
#include "lumilang_records_rig.h"
#include "luminode.h"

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
    for (int point = 0; point < POINTS; point++) {
        seed = seed * 1664525u + 1013904223u;
        a[point] = polar ? (seed >> 8) % 5001u / 100.0 : (seed >> 8) % 10001u / 100.0;
        seed = seed * 1664525u + 1013904223u;
        b[point] = polar ? (seed >> 8) % 360001u / 1000.0 - 180.0 : (seed >> 8) % 10001u / 100.0;
        const char *form = polar ? "%s{\"radius\":%.2f,\"angle\":%.3f}" : "%s[%.2f,%.2f]";
        at += snprintf(doc + at, sizeof doc - (size_t) at, form, point ? "," : "", a[point], b[point]);
    }
    snprintf(doc + at, sizeof doc - (size_t) at, "]}}");
    luminode_pack_points = packed;
    lumilang_report_t report;
    esp_err_t built = lumilang_load(doc, NULL, &report);
    luminode_pack_points = false;
    rig_run(rig_now() + 5);
    int32_t drawn[2 * POINTS];
    int held = built == ESP_OK ? lumilang_line_debug_points("ln", drawn, POINTS) : -1;
    if (held < 0) {
        snprintf(why, size, "the line did not build: %.80s", doc);
        return false;
    }
    if (held - 1 != POINTS - 1) {   /* an open line draws a segment between each two points it holds */
        snprintf(why, size, "%d segments drawn, not %d", held - 1, POINTS - 1);
        return false;
    }
    for (int point = 0; point < POINTS; point++)
        if (!point_holds(drawn[2 * point], drawn[2 * point + 1], reference(a[point], b[point], polar, turn), why, size))
            return false;
    return true;
}

static void points_land_within_a_pixel(void)
{
    world();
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
    check("turned, polar and plain points land within 1 px of a reference, 1 px only at a tie", held, why);
    printf("        %ld points, %ld a pixel off at a tie\n", s_points, s_off_by_one);
}

/* A moved line's dirty list (lumilang_line_frame.inc) counts a part of the screen's pixels in 32 bits: lumim_area_px()
 * against the 64-bit product line_area_px() took before, every side 0..4096 against every other and 0..65535 against
 * the largest. @req FMT-30 */
static void screen_parts_count_in_32_bits(void)
{
    char why[160] = "";
    long cases = 0;
    for (uint32_t width = 0; width <= 4096; width++)
        for (uint32_t height = 0; height <= 4096; height++, cases++)
            if ((int64_t) lumim_area_px(width, height) != (int64_t) width * height && !why[0])
                snprintf(why, sizeof why, "%u x %u px gave %u", (unsigned) width, (unsigned) height, (unsigned) lumim_area_px(width, height));
    for (uint32_t side = 0; side <= 65535; side++, cases += 2)
        if (((int64_t) lumim_area_px(side, 65535) != (int64_t) side * 65535 || (int64_t) lumim_area_px(65535, side) != (int64_t) side * 65535) && !why[0])
            snprintf(why, sizeof why, "%u x 65535 px gave %u", (unsigned) side, (unsigned) lumim_area_px(side, 65535));
    check("a part of the screen's pixels in 32 bits equals the 64-bit product, every side to 4096 and to 65535", !why[0] && cases == 4097L * 4097 + 2 * 65536, why);
}

RUN_ALL(points_land_within_a_pixel, screen_parts_count_in_32_bits)
