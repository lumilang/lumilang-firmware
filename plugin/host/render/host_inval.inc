/* --inval with --phases, a part of host_render.c: per refresh, LVGL's invalidations, its joined areas and bands against
 * the pixels that changed; then a full redraw, whose changes off every flushed band's border no invalidation reached.
 * Native only. @req UI-92 */
#if defined(__wasm__)
static void inv_open(void) {}
static void inv_frame(int tag, uint32_t bands) { (void) tag; (void) bands; }
static void inv_band(const lv_area_t *a) { (void) a; }
static void inv_stale(void) {}
#else
#include "lvgl_private.h"   /* the display's joined areas, read at LV_EVENT_RENDER_START */

static uint8_t *s_inv_prev, *s_inv_join, *s_inv_raw, *s_inv_edge;
static struct { uint32_t raw, areas; uint64_t raw_px, area_px, union_px; } s_inv_f;
static int s_inv_frame;

static void inv_mark(uint8_t *m, const lv_area_t *a)
{
    for (int32_t y = a->y1; y <= a->y2; y++) memset(m + (size_t) y * s_w + a->x1, 1, (size_t) (a->x2 - a->x1 + 1));
}

static uint64_t inv_count(const uint8_t *m)
{
    uint64_t n = 0;
    for (size_t i = 0, k = (size_t) s_w * s_h; i < k; i++) n += m[i];
    return n;
}

static void inv_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_INVALIDATE_AREA) {
        const lv_area_t *a = lv_event_get_param(e);
        s_inv_f.raw++;
        s_inv_f.raw_px += (uint64_t) lv_area_get_size(a);
        inv_mark(s_inv_raw, a);
        return;
    }
    memset(s_inv_join, 0, (size_t) s_w * s_h);
    for (uint32_t i = 0; i < s_disp->inv_p; i++) {
        if (s_disp->inv_area_joined[i]) continue;
        s_inv_f.areas++;
        s_inv_f.area_px += (uint64_t) lv_area_get_size(&s_disp->inv_areas[i]);
        inv_mark(s_inv_join, &s_disp->inv_areas[i]);
    }
    s_inv_f.union_px += inv_count(s_inv_join);
}

static void inv_open(void)
{
    if (!s_inv) return;
    size_t n = (size_t) s_w * s_h;
    s_inv_prev = malloc(n * 3);
    s_inv_join = malloc(n);
    s_inv_raw = calloc(n, 1);
    s_inv_edge = calloc(n, 1);
    if (!s_inv_prev || !s_inv_join || !s_inv_raw || !s_inv_edge) {
        fprintf(stderr, "--inval: no memory for %zu px of masks\n", n);
        exit(EXIT_FAILURE);
    }
    lv_display_add_event_cb(s_disp, inv_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(s_disp, inv_cb, LV_EVENT_RENDER_START, NULL);
}

/* A flushed band's border. */
static void inv_band(const lv_area_t *a)
{
    if (!s_inv) return;
    for (int32_t x = a->x1; x <= a->x2; x++) s_inv_edge[(size_t) a->y1 * s_w + x] = s_inv_edge[(size_t) a->y2 * s_w + x] = 1;
    for (int32_t y = a->y1; y <= a->y2; y++) s_inv_edge[(size_t) y * s_w + a->x1] = s_inv_edge[(size_t) y * s_w + a->x2] = 1;
}

/* Pixels that differ from `was`, their bounding box, and how many of them lie on no band's border. */
static uint64_t inv_diff(const uint8_t *was, lv_area_t *bb, uint64_t *off_edge)
{
    uint64_t n = 0, off = 0;
    *bb = (lv_area_t) { s_w, s_h, -1, -1 };
    for (int y = 0; y < s_h; y++)
        for (int x = 0; x < s_w; x++) {
            size_t i = (size_t) y * s_w + x;
            if (!memcmp(was + i * 3, s_rgb + i * 3, 3)) continue;
            n++;
            off += !s_inv_edge[i];
            bb->x1 = LV_MIN(bb->x1, x);
            bb->y1 = LV_MIN(bb->y1, y);
            bb->x2 = LV_MAX(bb->x2, x);
            bb->y2 = LV_MAX(bb->y2, y);
        }
    if (off_edge) *off_edge = off;
    return n;
}

static uint64_t inv_hash(void)
{
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0, n = (size_t) s_w * s_h * 3; i < n; i++) h = (h ^ s_rgb[i]) * 1099511628211ULL;
    return h;
}

/* After a board-loop pass: its line if it drew `bands`, and the panel it leaves as the next one's before. */
static void inv_frame(int tag, uint32_t bands)
{
    if (!s_inv) return;
    s_inv_frame++;
    if (bands) {
        lv_area_t bb;
        uint64_t ch = inv_diff(s_inv_prev, &bb, NULL);
        fprintf(stderr, "@@INV {\"phase\":%d,\"frame\":%d,\"raw\":%u,\"raw_px\":%llu,\"raw_union_px\":%llu,"
                "\"areas\":%u,\"area_px\":%llu,\"union_px\":%llu,\"bands\":%u,\"changed_px\":%llu,"
                "\"changed_bbox_px\":%lld,\"fb\":\"%016llx\"}\n",
                tag, s_inv_frame, s_inv_f.raw, (unsigned long long) s_inv_f.raw_px,
                (unsigned long long) inv_count(s_inv_raw), s_inv_f.areas, (unsigned long long) s_inv_f.area_px,
                (unsigned long long) s_inv_f.union_px, bands, (unsigned long long) ch,
                ch ? (long long) lv_area_get_size(&bb) : 0LL, (unsigned long long) inv_hash());
        memset(&s_inv_f, 0, sizeof s_inv_f);
        memset(s_inv_raw, 0, (size_t) s_w * s_h);
    }
    memcpy(s_inv_prev, s_rgb, (size_t) s_w * s_h * 3);
}

static void inv_stale(void)
{
    if (!s_inv) return;
    memcpy(s_inv_prev, s_rgb, (size_t) s_w * s_h * 3);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
    lv_area_t bb;
    uint64_t off, st = inv_diff(s_inv_prev, &bb, &off);
    printf(",\"stale_px\":%llu,\"stale_off_edge\":%llu", (unsigned long long) st, (unsigned long long) off);
    if (st) printf(",\"stale_bbox\":[%d,%d,%d,%d]", (int) bb.x1, (int) bb.y1, (int) bb.x2, (int) bb.y2);
}
#endif
