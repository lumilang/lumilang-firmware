/* A hit shape's arithmetic, asked directly: a star and a U as unions of convex pieces against a reference that never
 * sees the pieces, every pixel along their shared edges, a circle and an ellipse, either winding, and random circles and
 * ellipses against the int64 test the 32-bit one replaced. @req UI-88 @req FMT-30
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -o test_lumilang_hit test_lumilang_hit.c -I../main -I../../lumilang/engine -I../../lumilang/include -lm && ./test_lumilang_hit
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lumilang_hit_math.h"
#include "theme/lumilang_theme_data.h"   /* LUMILANG_SIN_Q, which lumilang_math.h's fx_sin_deg() reads: the firmware links it from lumilang_theme.c */

static int checks, fails;

static int64_t hit_cross(hit_pt_t o, hit_pt_t a, hit_pt_t b)
{
    return (int64_t) (a.x - o.x) * (b.y - o.y) - (int64_t) (a.y - o.y) * (b.x - o.x);
}

static void ok(bool cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    } else {
        printf("  ok    %s\n", what);
    }
}

/* ------------------------------------------------------------------ blob --- */

typedef struct { int16_t w[160]; int n; } blob_t;

static void blob_poly(blob_t *b, const hit_pt_t *p, int n)
{
    b->w[b->n++] = (int16_t) (HIT_POLY | n << 4);
    for (int i = 0; i < n; i++) {
        b->w[b->n++] = (int16_t) p[i].x;
        b->w[b->n++] = (int16_t) p[i].y;
    }
    b->w[0]++;
}

static void blob_round(blob_t *b, int kind, int cx, int cy, int rx, int ry)
{
    b->w[b->n++] = (int16_t) (kind | 0 << 4);
    b->w[b->n++] = (int16_t) cx;
    b->w[b->n++] = (int16_t) cy;
    b->w[b->n++] = (int16_t) rx;
    if (kind == HIT_ELLIPSE) b->w[b->n++] = (int16_t) ry;
    b->w[0]++;
}

static void blob_init(blob_t *b)
{
    memset(b, 0, sizeof *b);
    b->n = 1;
}

static void rect(blob_t *b, int x0, int y0, int x1, int y1)
{
    hit_pt_t r[4] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } };
    blob_poly(b, r, 4);
}

/* ------------------------------------------------------------- reference --- */

/* A concave ring, edges inclusive, by crossing number: nothing like the half-plane tests. */
static bool ref_inside(const hit_pt_t *p, int n, hit_pt_t q)
{
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        hit_pt_t a = p[i], b = p[j];
        if (hit_cross(a, b, q) == 0 && q.x >= (a.x < b.x ? a.x : b.x) && q.x <= (a.x > b.x ? a.x : b.x)
            && q.y >= (a.y < b.y ? a.y : b.y) && q.y <= (a.y > b.y ? a.y : b.y))
            return true;   /* on an edge */
        if ((a.y > q.y) != (b.y > q.y)) {
            double x = a.x + (double) (q.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (q.x < x) in = !in;
        }
    }
    return in;
}

static unsigned long long seed = 12345;
static int rnd(int n)
{
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (int) ((seed >> 33) % (unsigned) n);
}

/* ------------------------------------------------------------------ cases --- */

static hit_pt_t STAR[10];
static blob_t star_blob;

static void star_build(void)
{
    hit_pt_t inner[5];
    for (int i = 0; i < 5; i++) {
        double a = -M_PI / 2 + i * 2 * M_PI / 5, b = a + M_PI / 5;
        STAR[2 * i] = (hit_pt_t) { 5000 + (int) lround(4800 * cos(a)), 5000 + (int) lround(4800 * sin(a)) };
        STAR[2 * i + 1] = (hit_pt_t) { 5000 + (int) lround(1900 * cos(b)), 5000 + (int) lround(1900 * sin(b)) };
        inner[i] = STAR[2 * i + 1];
    }
    blob_init(&star_blob);
    blob_poly(&star_blob, inner, 5);
    for (int i = 0; i < 5; i++) {
        hit_pt_t t[3] = { STAR[2 * i], inner[(i + 4) % 5], inner[i] };
        blob_poly(&star_blob, t, 3);
    }
}

static const hit_pt_t U_RING[8] = { { 0, 0 }, { 3000, 0 }, { 3000, 5000 }, { 7000, 5000 }, { 7000, 0 }, { 10000, 0 }, { 10000, 10000 }, { 0, 10000 } };

static void u_build(blob_t *b)
{
    blob_init(b);
    rect(b, 0, 0, 3000, 5000);
    rect(b, 0, 5000, 10000, 10000);
    rect(b, 7000, 0, 10000, 5000);
}

/* Every pixel of a w x h box against the concave ring. */
static void sweep(const blob_t *b, const hit_pt_t *ring, int n, int w, int h, const char *what)
{
    int wrong = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            bool got = hit_test(b->w, w, h, x, y), want = ref_inside(ring, n, hit_unit(x, y, w, h));
            if (got != want) wrong++;
        }
    char msg[160];
    snprintf(msg, sizeof msg, "%s: every pixel of %dx%d agrees with the reference (%d wrong)", what, w, h, wrong);
    ok(wrong == 0, msg);
}

/* Whether u lies on the segment a-c. */
static bool on_edge(hit_pt_t a, hit_pt_t c, hit_pt_t u)
{
    return hit_cross(a, c, u) == 0 && u.x >= (a.x < c.x ? a.x : c.x) && u.x <= (a.x > c.x ? a.x : c.x)
           && u.y >= (a.y < c.y ? a.y : c.y) && u.y <= (a.y > c.y ? a.y : c.y);
}

/* How many pieces of the blob have u on an edge. */
static int pieces_on(const blob_t *b, hit_pt_t u)
{
    const int16_t *q = b->w + 1;
    int on = 0;
    for (int k = 0; k < b->w[0]; k++) {
        int n = q[0] >> 4;
        q++;
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            if (on_edge((hit_pt_t) { q[2 * i], q[2 * i + 1] }, (hit_pt_t) { q[2 * j], q[2 * j + 1] }, u)) {
                on++;
                break;
            }
        }
        q += 2 * n;
    }
    return on;
}

/* Pixels exactly on an edge two pieces share: each must hit; -1 if one does not. */
static int seam_pixels(const blob_t *b, int w, int h)
{
    int found = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (pieces_on(b, hit_unit(x, y, w, h)) >= 2) {
                found++;
                if (!hit_test(b->w, w, h, x, y)) return -1;
            }
    return found;
}

static void star_and_u(void)
{
    star_build();
    sweep(&star_blob, STAR, 10, 200, 200, "a star of a pentagon and five tips");
    sweep(&star_blob, STAR, 10, 101, 101, "the same star on an odd box, where seams fall on pixel centres");
    sweep(&star_blob, STAR, 10, 77, 41, "a star in a wide box");
    sweep(&star_blob, STAR, 10, 9, 9, "a star in 9x9");
    blob_t u;
    u_build(&u);
    sweep(&u, U_RING, 8, 101, 101, "a U of three pieces on an odd box");
    sweep(&u, U_RING, 8, 105, 105, "the U on a box whose pixel centres fall on its seams");
    sweep(&u, U_RING, 8, 100, 60, "a U on an even, wide box");
    sweep(&u, U_RING, 8, 46, 46, "a U at 7 mm");
    int s = seam_pixels(&u, 105, 105);
    ok(s > 50, "the U's seams are walked: pixels exactly on a shared edge exist and every one hits");
    blob_t sq;
    blob_init(&sq);
    hit_pt_t lo[3] = { { 0, 0 }, { 10000, 0 }, { 10000, 10000 } }, hi[3] = { { 0, 0 }, { 10000, 10000 }, { 0, 10000 } };
    blob_poly(&sq, lo, 3);
    blob_poly(&sq, hi, 3);
    int dg = seam_pixels(&sq, 99, 99), miss = 0;
    for (int y = 0; y < 99; y++)
        for (int x = 0; x < 99; x++) miss += !hit_test(sq.w, 99, 99, x, y);
    ok(dg == 99 && miss == 0, "a square cut on its diagonal: all 99 pixels on the cut hit, and no pixel of the square is dead");
    ok(!hit_test(u.w, 101, 101, 50, 20), "a tap in the notch of the U does not hit");
    ok(hit_test(u.w, 101, 101, 50, 80), "a tap on the U's base hits");
    ok(hit_test(u.w, 101, 101, 5, 5) && hit_test(u.w, 101, 101, 95, 5), "both arms hit at their tops");
    ok(hit_test(star_blob.w, 101, 101, 50, 50) && !hit_test(star_blob.w, 101, 101, 2, 2), "a star hits at its centre and not at its box corner");
    /* a tip */
    ok(hit_test(star_blob.w, 101, 101, 50, 8) && !hit_test(star_blob.w, 101, 101, 40, 10), "a star hits near a tip and not beside it");
}

static void random_points(void)
{
    blob_t u;
    u_build(&u);
    int wrong = 0, ins = 0;
    for (int i = 0; i < 1000; i++) {
        int w = 20 + rnd(300), h = 20 + rnd(200), x = rnd(w), y = rnd(h);
        bool star = i & 1;
        bool got = hit_test((star ? star_blob : u).w, w, h, x, y);
        bool want = ref_inside(star ? STAR : U_RING, star ? 10 : 8, hit_unit(x, y, w, h));
        ins += want;
        if (got != want) wrong++;
    }
    char msg[120];
    snprintf(msg, sizeof msg, "1000 random points in random boxes against the reference: %d wrong, %d inside", wrong, ins);
    ok(wrong == 0 && ins > 300 && ins < 800, msg);
}

static void rects_and_round(void)
{
    int miss = 0;
    static const int SIZES[][2] = { { 1, 1 }, { 2, 3 }, { 7, 3 }, { 46, 46 }, { 320, 240 }, { 480, 320 } };
    blob_t r;
    blob_init(&r);
    rect(&r, 0, 0, 10000, 10000);
    for (unsigned k = 0; k < sizeof SIZES / sizeof SIZES[0]; k++)
        for (int y = 0; y < SIZES[k][1]; y++)
            for (int x = 0; x < SIZES[k][0]; x++) miss += !hit_test(r.w, SIZES[k][0], SIZES[k][1], x, y);
    ok(miss == 0, "a shape that is the whole box hits every pixel of every box, down to 1x1");

    blob_t c;
    blob_init(&c);
    blob_round(&c, HIT_CIRCLE, 5000, 5000, 5000, 0);
    int bad = 0, in = 0, w = 120, h = 80;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            double dx = x + 0.5 - w / 2.0, dy = y + 0.5 - h / 2.0, d = sqrt(dx * dx + dy * dy);
            if (fabs(d - h / 2.0) < 0.06) continue;   /* on the edge to within rounding */
            bool got = hit_test(c.w, w, h, x, y);
            in += got;
            if (got != (d < h / 2.0)) bad++;
        }
    char msg[120];
    snprintf(msg, sizeof msg, "a circle is round in a wide box: radius is of the shorter side (%d wrong, area %d)", bad, in);
    ok(bad == 0 && abs(in - (int) (M_PI * 40 * 40)) < 60, msg);

    blob_t e;
    blob_init(&e);
    blob_round(&e, HIT_ELLIPSE, 5000, 5000, 5000, 2500);
    bad = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            double dx = (x + 0.5 - w / 2.0) / (w / 2.0), dy = (y + 0.5 - h / 2.0) / (h / 4.0), d = sqrt(dx * dx + dy * dy);
            if (fabs(d - 1) < 0.002) continue;
            if (hit_test(e.w, w, h, x, y) != (d < 1)) bad++;
        }
    ok(bad == 0, "an ellipse of half the height fills the width and half the height");
    ok(!hit_test(e.w, w, h, 0, 0) && hit_test(e.w, w, h, 60, 40), "an ellipse misses the box corner and hits its centre");
}

/* The int64 test hit_test() had for one circle or ellipse: the reference its 32-bit form must match. */
static bool reference_round(int kind, int32_t centre_x, int32_t centre_y, int32_t first, int32_t second, int32_t width, int32_t height,
                            int32_t x, int32_t y)
{
    hit_pt_t unit = hit_unit(x, y, width, height);
    int32_t side = width < height ? width : height;
    int64_t radius_x = kind == HIT_CIRCLE ? ((int64_t) first * side + width / 2) / width : first;
    int64_t radius_y = kind == HIT_CIRCLE ? ((int64_t) first * side + height / 2) / height : second;
    int64_t across = unit.x - centre_x, down = unit.y - centre_y;
    return radius_x > 0 && radius_y > 0
           && (across * radius_y) * (across * radius_y) + (down * radius_x) * (down * radius_x) <= (radius_x * radius_y) * (radius_x * radius_y);
}

static uint32_t s_draw = 2463534242u;

static uint32_t draw(void)
{
    s_draw ^= s_draw << 13;
    s_draw ^= s_draw >> 17;
    s_draw ^= s_draw << 5;
    return s_draw;
}

/* An int16 word: an edge, or a random one. */
static int32_t word_draw(void)
{
    static const int32_t edges[] = { -32768, -32767, -1, 0, 1, 2, HIT_MIN, HIT_ONE / 2, HIT_ONE, HIT_MAX, 32766, 32767 };
    uint32_t pick = draw();
    return pick % 3 ? (int16_t) draw() : edges[pick / 3 % (sizeof edges / sizeof edges[0])];
}

/* A box side a record holds (int16): small ones most, and the largest. */
static int32_t side_draw(void)
{
    uint32_t pick = draw();
    return pick % 8 == 0 ? 32767 - (int32_t) (pick >> 3) % 3 : 1 + (int32_t) ((pick >> 3) % (pick % 2 ? 64u : 2048u));
}

/* Circles and ellipses of every int16 centre and radius in boxes up to 32767 px, at points in and around the box, and
 * ellipses through the point, where the test is an equality. */
static void round_matches_int64(void)
{
    long wrong = 0, inside = 0, outside = 0;
    for (long shape = 0; shape < 200000; shape++) {
        int kind = shape % 2 ? HIT_CIRCLE : HIT_ELLIPSE;
        int32_t centre_x = word_draw(), centre_y = word_draw(), first = word_draw(), second = word_draw();
        int32_t width = side_draw(), height = side_draw();
        blob_t blob;
        blob_init(&blob);
        blob_round(&blob, kind, centre_x, centre_y, first, second);
        for (int point = 0; point < 40; point++) {
            int32_t x = (int32_t) (draw() % (3u * (uint32_t) width)) - width, y = (int32_t) (draw() % (3u * (uint32_t) height)) - height;
            bool want = reference_round(kind, centre_x, centre_y, first, second, width, height, x, y);
            wrong += hit_test(blob.w, width, height, x, y) != want;
            inside += want;
            outside += !want;
        }
    }
    char message[160];
    snprintf(message, sizeof message, "8M points of 200,000 random circles and ellipses: %ld differ from the int64 test (%ld in, %ld out)",
             wrong, inside, outside);
    ok(wrong == 0 && inside > 100000 && outside > 100000, message);
    static const int32_t RIM[][4] = { { 3, 0, 4, 0 }, { 5, 0, 0, 0 }, { 0, 0, 5, 0 }, { 3, 0, 4, 1 }, { 5, 1, 0, 0 } };   /* across = scale x [0] + [1], down = scale x [2] + [3] */
    wrong = inside = 0;
    for (long shape = 0; shape < 200000; shape++) {   /* radii 5 x scale: on the rim, or one unit out */
        int32_t width = side_draw(), height = side_draw(), x = (int32_t) (draw() % (uint32_t) width), y = (int32_t) (draw() % (uint32_t) height);
        int32_t scale_x = 1 + (int32_t) (draw() % 6553), scale_y = 1 + (int32_t) (draw() % 6553);
        const int32_t *rim = RIM[shape % 5];
        uint32_t signs = draw();
        hit_pt_t unit = hit_unit(x, y, width, height);
        int32_t centre_x = unit.x - (signs & 1 ? -1 : 1) * (scale_x * rim[0] + rim[1]);
        int32_t centre_y = unit.y - (signs & 2 ? -1 : 1) * (scale_y * rim[2] + rim[3]);
        if (centre_x < INT16_MIN || centre_x > INT16_MAX || centre_y < INT16_MIN || centre_y > INT16_MAX) continue;
        blob_t ellipse;
        blob_init(&ellipse);
        blob_round(&ellipse, HIT_ELLIPSE, centre_x, centre_y, 5 * scale_x, 5 * scale_y);
        bool want = reference_round(HIT_ELLIPSE, centre_x, centre_y, 5 * scale_x, 5 * scale_y, width, height, x, y);
        wrong += hit_test(ellipse.w, width, height, x, y) != want;
        inside += want;
    }
    snprintf(message, sizeof message, "and ellipses through the point, on the rim or one unit out: %ld differ (%ld on the rim)", wrong, inside);
    ok(wrong == 0 && inside > 50000, message);
}

/* Either winding is the same area: the test is which side of every edge, not a sign. */
static void winding(void)
{
    hit_pt_t ccw[4] = { { 0, 0 }, { 10000, 0 }, { 10000, 10000 }, { 0, 10000 } }, cw[4] = { { 0, 0 }, { 0, 10000 }, { 10000, 10000 }, { 10000, 0 } };
    blob_t a, b;
    blob_init(&a);
    blob_init(&b);
    blob_poly(&a, ccw, 4);
    blob_poly(&b, cw, 4);
    int differ = 0;
    for (int y = 0; y < 30; y++)
        for (int x = 0; x < 40; x++) differ += hit_test(a.w, 40, 30, x, y) != hit_test(b.w, 40, 30, x, y) || !hit_test(a.w, 40, 30, x, y);
    ok(differ == 0, "a ring wound clockwise holds the same pixels as the same ring wound counter-clockwise: all of a 40x30 box");
}

int main(void)
{
    star_and_u();
    random_points();
    rects_and_round();
    winding();
    round_matches_int64();
    printf("UI-88 hit shapes: %d checks, %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
