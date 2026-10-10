/* Writes the golden file of the hit-shape arithmetic: lumilang_hit_math.h's hit_test() and hit_outline() on a deterministic grid of
 * shapes, boxes and pixels. The Python (uihit.py) and JavaScript (hitshape.js) copies are held to this output by lumilang/test_hit_golden.*. @req UI-103
 *
 *     cc -Wall -Wextra -Werror -o hit_grid hit_grid.c -I../main && ./hit_grid > ../../lumilang/hit_golden.txt
 */
#include <stdio.h>
#include <string.h>

#include "lumilang_hit_math.h"

#define MAX_AXIS 96

typedef struct { int16_t words[96]; int count; } blob_t;

static void blob_start(blob_t *blob)
{
    memset(blob, 0, sizeof *blob);
    blob->count = 1;
}

static void blob_polygon(blob_t *blob, int count, const int *coordinates)
{
    blob->words[blob->count++] = (int16_t) (HIT_POLY | count << 4);
    for (int index = 0; index < 2 * count; index++) blob->words[blob->count++] = (int16_t) coordinates[index];
    blob->words[0]++;
}

static void blob_rectangle(blob_t *blob, int x0, int y0, int x1, int y1)
{
    blob_polygon(blob, 4, (int[]) { x0, y0, x1, y0, x1, y1, x0, y1 });
}

static void blob_round(blob_t *blob, int kind, int centre_x, int centre_y, int radius_x, int radius_y)
{
    blob->words[blob->count++] = (int16_t) kind;
    blob->words[blob->count++] = (int16_t) centre_x;
    blob->words[blob->count++] = (int16_t) centre_y;
    blob->words[blob->count++] = (int16_t) radius_x;
    if (kind == HIT_ELLIPSE) blob->words[blob->count++] = (int16_t) radius_y;
    blob->words[0]++;
}

/* The coordinates asked along one side of length n, with `margin` pixels outside it: all of them when few, else the
 * edges, the middle and every 11th. */
static int axis(int length, int margin, int *out)
{
    int found = 0, lo = -margin, hi = length - 1 + margin, mid = length / 2;
    for (int coordinate = lo; coordinate <= hi; coordinate++) {
        bool edge = coordinate < 3 || coordinate > length - 4, centre = coordinate >= mid - 1 && coordinate <= mid + 1;
        if (hi - lo < 40 || edge || centre || coordinate % 11 == 0) out[found++] = coordinate;
    }
    return found;
}

static void grid_head(const char *kind, const char *name, int width, int height, int margin, int *columns, int *rows, int *column_count, int *row_count)
{
    *column_count = axis(width < 1 ? 1 : width, margin, columns);
    *row_count = axis(height < 1 ? 1 : height, margin, rows);
    printf("%s %s %d %d\n", kind, name, width, height);
    printf("x");
    for (int index = 0; index < *column_count; index++) printf(" %d", columns[index]);
    printf("\ny");
    for (int index = 0; index < *row_count; index++) printf(" %d", rows[index]);
    printf("\n");
}

static void hit_case(const char *name, const blob_t *blob, int width, int height)
{
    int columns[MAX_AXIS], rows[MAX_AXIS], column_count, row_count;
    printf("blob");
    for (int index = 0; index < blob->count; index++) printf(" %d", blob->words[index]);
    printf("\n");
    grid_head("hit", name, width, height, 2, columns, rows, &column_count, &row_count);
    for (int row = 0; row < row_count; row++) {
        for (int index = 0; index < column_count; index++) putchar(hit_test(blob->words, width, height, columns[index], rows[row]) ? '#' : '.');
        putchar('\n');
    }
}

/* lumilang_hit.inc's polygon_covers(): points and the pixel doubled, a pixel by its centre, the pad doubled. */
static bool covers(const int *points, int count, int x, int y, int pad)
{
    hit_pt_t pad_index[16];
    for (int box_index = 0; box_index < count; box_index++) pad_index[box_index] = (hit_pt_t) { 2 * points[2 * box_index], 2 * points[2 * box_index + 1] };
    return hit_outline(pad_index, count, (hit_pt_t) { 2 * x + 1, 2 * y + 1 }, 2 * pad);
}

static void outline_case(const char *name, int count, const int *points, int pad, int width, int height)
{
    int columns[MAX_AXIS], rows[MAX_AXIS], column_count, row_count;
    printf("pad %d\nring", pad);
    for (int index = 0; index < 2 * count; index++) printf(" %d", points[index]);
    printf("\n");
    grid_head("outline", name, width, height, pad + 2, columns, rows, &column_count, &row_count);
    for (int row = 0; row < row_count; row++) {
        for (int index = 0; index < column_count; index++) putchar(covers(points, count, columns[index], rows[row], pad) ? '#' : '.');
        putchar('\n');
    }
}

/* One name per shape, built by one function each. */
typedef void (*shape_builder)(blob_t *);

static void s_full(blob_t *blob) { blob_rectangle(blob, 0, 0, HIT_ONE, HIT_ONE); }
static void s_quarter(blob_t *blob) { blob_rectangle(blob, 2500, 2500, 7500, 7500); }
static void s_outside(blob_t *blob) { blob_rectangle(blob, HIT_MIN, -5000, 15000, HIT_MAX); }
static void s_triangle_counterclockwise(blob_t *blob) { blob_polygon(blob, 3, (int[]) { 0, 0, 10000, 0, 5000, 10000 }); }
static void s_triangle_clockwise(blob_t *blob) { blob_polygon(blob, 3, (int[]) { 0, 0, 5000, 10000, 10000, 0 }); }
static void s_square_on_corner(blob_t *blob) { blob_polygon(blob, 4, (int[]) { 5000, 0, 10000, 5000, 5000, 10000, 0, 5000 }); }
static void s_collinear(blob_t *blob) { blob_polygon(blob, 5, (int[]) { 0, 0, 5000, 0, 10000, 0, 10000, 10000, 0, 10000 }); }
static void s_eight_sided(blob_t *blob)
{
    blob_polygon(blob, 8, (int[]) { 3000, 0, 7000, 0, 10000, 3000, 10000, 7000, 7000, 10000, 3000, 10000, 0, 7000, 0, 3000 });
}
static void s_sliver(blob_t *blob) { blob_polygon(blob, 3, (int[]) { 0, 0, 10000, 3333, 10000, 3334 }); }
static void s_triangle_beyond_box(blob_t *blob) { blob_polygon(blob, 3, (int[]) { HIT_MIN, HIT_MIN, HIT_MAX, 0, 0, HIT_MAX }); }
static void s_notched(blob_t *blob)
{
    blob_rectangle(blob, 0, 0, 3000, 5000);
    blob_rectangle(blob, 0, 5000, 10000, 10000);
    blob_rectangle(blob, 7000, 0, 10000, 5000);
}
static void s_diagonal(blob_t *blob)
{
    blob_polygon(blob, 3, (int[]) { 0, 0, 10000, 0, 10000, 10000 });
    blob_polygon(blob, 3, (int[]) { 0, 0, 10000, 10000, 0, 10000 });
}
static void s_pentagon_star(blob_t *blob)
{
    static const int inner[10] = { 5000, 3100, 6800, 4400, 6100, 6500, 3900, 6500, 3200, 4400 };
    blob_polygon(blob, 5, inner);
    for (int index = 0; index < 5; index++) {
        static const int tip[10] = { 5000, 200, 9800, 3700, 8000, 9500, 2000, 9500, 200, 3700 };
        int first = (index + 4) % 5;
        blob_polygon(blob, 3, (int[]) { tip[2 * index], tip[2 * index + 1], inner[2 * first], inner[2 * first + 1], inner[2 * index], inner[2 * index + 1] });
    }
}
static void s_overlap(blob_t *blob)
{
    blob_rectangle(blob, 0, 0, 6000, 6000);
    blob_rectangle(blob, 4000, 4000, 10000, 10000);
    blob_round(blob, HIT_CIRCLE, 5000, 5000, 2000, 0);
}
static void s_eight_pieces(blob_t *blob)
{
    for (int index = 0; index < 8; index++) blob_rectangle(blob, index * 1250, index * 1250, index * 1250 + 1250, index * 1250 + 1250);
}
static void s_circle(blob_t *blob) { blob_round(blob, HIT_CIRCLE, 5000, 5000, 5000, 0); }
static void s_circle_in_corner(blob_t *blob) { blob_round(blob, HIT_CIRCLE, 8000, 2000, 4000, 0); }
static void s_circle_big(blob_t *blob) { blob_round(blob, HIT_CIRCLE, 5000, 5000, HIT_MAX, 0); }
static void s_circle_tiny(blob_t *blob) { blob_round(blob, HIT_CIRCLE, 5000, 5000, 1, 0); }
static void s_circle_outside(blob_t *blob) { blob_round(blob, HIT_CIRCLE, HIT_MIN, 12000, 9000, 0); }
static void s_ellipse(blob_t *blob) { blob_round(blob, HIT_ELLIPSE, 5000, 5000, 5000, 2500); }
static void s_ellipse_tall(blob_t *blob) { blob_round(blob, HIT_ELLIPSE, 3000, 6000, 1500, 9000); }
static void s_ellipse_big(blob_t *blob) { blob_round(blob, HIT_ELLIPSE, 0, 0, HIT_MAX, HIT_MAX); }
static void s_ellipse_flat(blob_t *blob) { blob_round(blob, HIT_ELLIPSE, 5000, 5000, 9000, 1); }
static void s_mixed(blob_t *blob)
{
    blob_round(blob, HIT_ELLIPSE, 2500, 5000, 2500, 3000);
    blob_polygon(blob, 3, (int[]) { 5000, 1000, 9000, 5000, 5000, 9000 });
    blob_round(blob, HIT_CIRCLE, 8500, 8500, 1200, 0);
}
/* Shapes lumilangcheck refuses that the panel still evaluates: no area, a zero radius, an empty blob. */
static void s_zero_radius(blob_t *blob) { blob_round(blob, HIT_CIRCLE, 5000, 5000, 0, 0); }
/* An edge on the unit of pixel -1 of a 7 and of a 9 wide box, where rounding toward zero and toward minus infinity part. */
static void s_edge_seven(blob_t *blob) { blob_rectangle(blob, -714, -714, 5000, 5000); }
static void s_edge_nine(blob_t *blob) { blob_rectangle(blob, -1666, -1666, 5000, 5000); }
static void s_flat(blob_t *blob) { blob_polygon(blob, 3, (int[]) { 0, 5000, 5000, 5000, 10000, 5000 }); }
static void s_slanted_line(blob_t *blob) { blob_polygon(blob, 4, (int[]) { 0, 0, 5000, 5000, 10000, 10000, 2500, 2500 }); }
static void s_dot(blob_t *blob) { blob_polygon(blob, 3, (int[]) { 5000, 5000, 5000, 5000, 5000, 5000 }); }
static void s_empty(blob_t *blob) { (void) blob; }

static const struct { const char *name; shape_builder build; } SHAPES[] = {
    { "full", s_full }, { "quarter", s_quarter }, { "outside", s_outside }, { "tri_ccw", s_triangle_counterclockwise }, { "tri_cw", s_triangle_clockwise },
    { "diamond", s_square_on_corner }, { "collinear", s_collinear }, { "octagon", s_eight_sided }, { "sliver", s_sliver },
    { "far_apex", s_triangle_beyond_box }, { "u", s_notched }, { "diagonal", s_diagonal }, { "star", s_pentagon_star }, { "overlap", s_overlap },
    { "eight_pieces", s_eight_pieces }, { "circle", s_circle }, { "circle_off", s_circle_in_corner }, { "circle_big", s_circle_big },
    { "circle_tiny", s_circle_tiny }, { "circle_outside", s_circle_outside }, { "ellipse", s_ellipse },
    { "ellipse_tall", s_ellipse_tall }, { "ellipse_big", s_ellipse_big }, { "ellipse_flat", s_ellipse_flat }, { "mixed", s_mixed },
    { "zero_radius", s_zero_radius }, { "empty", s_empty }, { "flat", s_flat }, { "slant", s_slanted_line }, { "dot", s_dot }, { "edge_seven", s_edge_seven }, { "edge_nine", s_edge_nine },
};

/* Every shape in the small and medium boxes, a few in the large ones. */
static const int BOXES[][2] = {
    { 0, 0 }, { 0, 5 }, { 1, 1 }, { 2, 3 }, { 7, 7 }, { 9, 9 }, { 13, 10 }, { 31, 17 }, { 46, 46 },
    { 101, 101 }, { 120, 80 }, { 320, 240 }, { 480, 320 },
};

static const char *const OUTLINES[] = { "star", "u", "bowtie", "triangle", "thin", "rect", "line", "single" };
static const int RING_STAR[] = { 20, 2, 25, 17, 38, 17, 28, 26, 32, 38, 20, 31, 8, 38, 12, 26, 2, 17, 15, 17 };
static const int RING_NOTCHED[] = { 2, 2, 12, 2, 12, 20, 28, 20, 28, 2, 38, 2, 38, 38, 2, 38 };
static const int RING_BOWTIE[] = { 2, 2, 38, 38, 38, 2, 2, 38 };
static const int RING_TRIANGLE[] = { 5, 35, 20, 3, 36, 35 };
static const int RING_THIN[] = { 3, 3, 4, 3, 38, 37, 37, 37 };
static const int RING_RECTANGLE[] = { 4, 4, 36, 4, 36, 30, 4, 30 };
static const int RING_LINE[] = { 4, 4, 36, 20, 4, 4 };   /* a ring with no area */
static const int RING_SINGLE[] = { 10, 10, 10, 10, 10, 10 };
static const int *const RINGS[] = { RING_STAR, RING_NOTCHED, RING_BOWTIE, RING_TRIANGLE, RING_THIN, RING_RECTANGLE, RING_LINE, RING_SINGLE };
static const int RING_POINT_COUNT[] = { 10, 8, 4, 3, 4, 4, 3, 3 };

int main(void)
{
    printf("# Generated by panel/test/hit_grid.c from lumilang_hit_math.h; do not edit. Regenerate: python3 lumilang/test_hit_golden.py --write\n");
    for (unsigned shape_index = 0; shape_index < sizeof SHAPES / sizeof SHAPES[0]; shape_index++) {
        for (unsigned box_index = 0; box_index < sizeof BOXES / sizeof BOXES[0]; box_index++) {
            int width = BOXES[box_index][0], height = BOXES[box_index][1];
            if (width >= 120 && shape_index % 5 != 1 && shape_index % 5 != 3) continue;
            blob_t blob;
            blob_start(&blob);
            SHAPES[shape_index].build(&blob);
            hit_case(SHAPES[shape_index].name, &blob, width, height);
        }
    }
    static const int PADS[] = { 0, 1, 3, 8 };
    for (unsigned ring_index = 0; ring_index < sizeof OUTLINES / sizeof OUTLINES[0]; ring_index++)
        for (unsigned pad_index = 0; pad_index < sizeof PADS / sizeof PADS[0]; pad_index++) outline_case(OUTLINES[ring_index], RING_POINT_COUNT[ring_index], RINGS[ring_index], PADS[pad_index], 40, 40);
    return 0;
}
