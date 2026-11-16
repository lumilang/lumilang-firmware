/* --inval with --phases, a part of host_render.c: per refresh, LVGL's invalidations, its joined areas and bands against
 * the pixels that changed; then a full redraw, whose changes off every flushed band's border no invalidation reached.
 * --inval-script FILE drives events instead of one patch, each summed and stale-checked (invalscan, in tools/).
 * INVAL_FINAL=DIR also leaves the panel each step ends on as DIR/<step>.rgb (tools/lumilangcompare.py's pixel diff).
 * Native only. @req UI-92 */
#if defined(__wasm__)
static void inv_open(void) {}
static void inv_frame(int tag, uint32_t bands) { (void) tag; (void) bands; }
static void inv_band(const lv_area_t *a) { (void) a; }
static void inv_stale(void) {}
static int inv_script(const char *path) { (void) path; return 0; }
#else
#include <execinfo.h>
#include "lvgl_private.h"   /* the display's joined areas, read at a refresh's first flush */

static uint8_t *s_inv_prev, *s_inv_join, *s_inv_raw, *s_inv_edge, *s_inv_got;
static struct { uint32_t raw, areas, overflow; uint64_t raw_px, area_px, union_px; } s_inv_f;
static int s_inv_frame;
static bool s_inv_unread;   /* a refresh started whose joined areas are not read yet */

/* A script step's sums, and the call stacks of its large raw areas and of the calls that overflowed LVGL's 32. */
enum { INV_STACKS = 8, INV_DEPTH = 28 };
static struct {
    int on, frames, drew, full;
    uint32_t overflow, raw;
    uint64_t union_px, changed_px, max_union_px;
    int n_stacks;
    struct { void *pc[INV_DEPTH]; int depth, n; uint64_t px; char why; } st[INV_STACKS];
} s_inv_ev;

static void inv_stack(char why, uint64_t px)
{
    void *pc[INV_DEPTH + 2];
    int d = backtrace(pc, INV_DEPTH + 2) - 2;   /* without inv_stack and inv_cb */
    if (d <= 0) return;
    for (int i = 0; i < s_inv_ev.n_stacks; i++)
        if (s_inv_ev.st[i].depth == d && s_inv_ev.st[i].why == why && !memcmp(s_inv_ev.st[i].pc, pc + 2, sizeof(void *) * (size_t) d)) {
            s_inv_ev.st[i].n++;
            return;
        }
    if (s_inv_ev.n_stacks == INV_STACKS) return;
    __typeof__(s_inv_ev.st[0]) *t = &s_inv_ev.st[s_inv_ev.n_stacks++];
    memcpy(t->pc, pc + 2, sizeof(void *) * (size_t) d);
    t->depth = d, t->n = 1, t->px = px, t->why = why;
}

/* Whether LVGL will join its areas into one box on this one (patches/lvgl/0014): none holds it and all 32 are taken. */
static int inv_overflows(const lv_area_t *a)
{
    if (s_disp->inv_p < LV_INV_BUF_SIZE) return 0;
    for (uint32_t i = 0; i < s_disp->inv_p; i++)
        if (lv_area_is_in(a, &s_disp->inv_areas[i], 0)) return 0;
    return 1;
}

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
        uint64_t px = (uint64_t) lv_area_get_size(a);
        s_inv_f.raw++;
        s_inv_f.raw_px += px;
        inv_mark(s_inv_raw, a);
        if (!s_inv_ev.on) return;
        if (inv_overflows(a)) {
            s_inv_f.overflow++;
            inv_stack('o', px);
        } else if (px * 4 >= (uint64_t) s_w * s_h) {
            inv_stack('a', px);   /* a quarter of the screen or more in one call */
        }
        return;
    }
    s_inv_unread = true;   /* LV_EVENT_REFR_START: LumiLang's frame sends no RENDER_START, so its first flush reads them */
}

/* The refresh's joined areas, as the display's list holds them while its bands are drawn. */
static void inv_joined(void)
{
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
    if (getenv("INVAL_DUMP")) s_inv_got = malloc(n * 3);
    if (!s_inv_prev || !s_inv_join || !s_inv_raw || !s_inv_edge) {
        fprintf(stderr, "--inval: no memory for %zu px of masks\n", n);
        exit(EXIT_FAILURE);
    }
    lv_display_add_event_cb(s_disp, inv_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(s_disp, inv_cb, LV_EVENT_REFR_START, NULL);
}

/* A flushed band's border. */
static void inv_band(const lv_area_t *a)
{
    if (!s_inv) return;
    if (s_inv_unread) {
        s_inv_unread = false;
        inv_joined();
    }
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
                "\"changed_bbox_px\":%lld,\"overflow\":%u,\"fb\":\"%016llx\"}\n",
                tag, s_inv_frame, s_inv_f.raw, (unsigned long long) s_inv_f.raw_px,
                (unsigned long long) inv_count(s_inv_raw), s_inv_f.areas, (unsigned long long) s_inv_f.area_px,
                (unsigned long long) s_inv_f.union_px, bands, (unsigned long long) ch,
                ch ? (long long) lv_area_get_size(&bb) : 0LL, (unsigned) s_inv_f.overflow, (unsigned long long) inv_hash());
        if (s_inv_ev.on) {
            s_inv_ev.drew++;
            s_inv_ev.raw += s_inv_f.raw;
            s_inv_ev.overflow += s_inv_f.overflow;
            s_inv_ev.union_px += s_inv_f.union_px;
            s_inv_ev.changed_px += ch;
            if (s_inv_f.union_px > s_inv_ev.max_union_px) s_inv_ev.max_union_px = s_inv_f.union_px;
            s_inv_ev.full += s_inv_f.union_px * 10 >= (uint64_t) s_w * s_h * 9;
        }
        memset(&s_inv_f, 0, sizeof s_inv_f);
        memset(s_inv_raw, 0, (size_t) s_w * s_h);
    }
    s_inv_ev.frames++;
    memcpy(s_inv_prev, s_rgb, (size_t) s_w * s_h * 3);
}

/* A full redraw: the pixels it changes, and how many of them lie on no flushed band's border (none reached them). */
static uint64_t inv_redraw(lv_area_t *bb, uint64_t *off)
{
    s_inv_ev.on = 0;
    lumilang_refresh_now();   /* what an animation invalidated after the last refresh is the next one's, not stale */
    memcpy(s_inv_prev, s_rgb, (size_t) s_w * s_h * 3);
    lv_obj_invalidate(lv_screen_active());
    lumilang_refresh_now();
    uint64_t st = inv_diff(s_inv_prev, bb, off);
    if (st && s_inv_got) memcpy(s_inv_got, s_inv_prev, (size_t) s_w * s_h * 3);   /* for inv_dump() */
    memcpy(s_inv_prev, s_rgb, (size_t) s_w * s_h * 3);
    memset(s_inv_edge, 0, (size_t) s_w * s_h);
    memset(&s_inv_f, 0, sizeof s_inv_f);
    memset(s_inv_raw, 0, (size_t) s_w * s_h);
    return st;
}

static void inv_stale(void)
{
    if (!s_inv) return;
    lv_area_t bb;
    uint64_t off, st = inv_redraw(&bb, &off);
    printf(",\"stale_px\":%llu,\"stale_off_edge\":%llu", (unsigned long long) st, (unsigned long long) off);
    if (st) printf(",\"stale_bbox\":[%d,%d,%d,%d]", (int) bb.x1, (int) bb.y1, (int) bb.x2, (int) bb.y2);
}

static int64_t ph_frame(void);
static void ph_patch(const char *state, const char *patch, lumilang_report_t *rep);
static void apply_theme(const char *json, const char *when);

/* Frames until four in a row draw nothing, at most `cap`. */
static void inv_settle(int cap)
{
    for (int quiet = 0, f = 0; f < cap && quiet < 4; f++) quiet = ph_frame() < 0 ? quiet + 1 : 0;
}

/* One step's line: its sums, its stacks as offsets from inv_cb, and what a full redraw then changed. */
/* INVAL_DUMP=DIR: an event whose panel a full redraw changes leaves DIR/<step>-got.rgb and -full.rgb behind. */
static void inv_dump(int step, const uint8_t *got)
{
    const char *dir = getenv("INVAL_DUMP");
    char path[512];
    const uint8_t *px[2] = { got, s_rgb };
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%d-%s.rgb", dir, step, i ? "full" : "got");
        FILE *f = fopen(path, "wb");
        if (f) fwrite(px[i], 1, (size_t) s_w * s_h * 3, f), fclose(f);
    }
}

static void inv_final(int step)   // namecheck: ok the inv_ prefix every function of this file carries
{
    const char *directory = getenv("INVAL_FINAL");
    if (!directory) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%d.rgb", directory, step);
    FILE *file = fopen(path, "wb");
    if (file) fwrite(s_rgb, 1, (size_t) s_w * s_h * 3, file), fclose(file);
}

static void inv_step_end(int step, const char *kind)
{
    lv_area_t bb;
    inv_final(step);
    uint64_t end = inv_hash(), off, st = inv_redraw(&bb, &off);
    if (st && s_inv_got) inv_dump(step, s_inv_got);
    fprintf(stderr, "@@INVEV {\"step\":%d,\"ev\":\"%s\",\"frames\":%d,\"drew\":%d,\"full\":%d,\"raw\":%u,"
            "\"overflow\":%u,\"union_px\":%llu,\"max_union_px\":%llu,\"changed_px\":%llu,\"stale_px\":%llu,"
            "\"stale_off_edge\":%llu,\"stale_bbox\":[%d,%d,%d,%d],\"end\":\"%016llx\",\"screen_px\":%d,\"lvgl_at\":%ld,"
            "\"stacks\":[", step, kind,
            s_inv_ev.frames, s_inv_ev.drew, s_inv_ev.full, s_inv_ev.raw, s_inv_ev.overflow,
            (unsigned long long) s_inv_ev.union_px, (unsigned long long) s_inv_ev.max_union_px,
            (unsigned long long) s_inv_ev.changed_px, (unsigned long long) st, (unsigned long long) off,
            (int) bb.x1, (int) bb.y1, (int) bb.x2, (int) bb.y2, (unsigned long long) end, s_w * s_h,
            (long) ((char *) lv_inv_area - (char *) inv_cb));   /* LVGL's place, when it is a shared object */
    for (int i = 0; i < s_inv_ev.n_stacks; i++) {
        fprintf(stderr, "%s{\"why\":\"%c\",\"n\":%d,\"px\":%llu,\"pc\":[", i ? "," : "", s_inv_ev.st[i].why,
                s_inv_ev.st[i].n, (unsigned long long) s_inv_ev.st[i].px);
        for (int k = 0; k < s_inv_ev.st[i].depth; k++)
            fprintf(stderr, "%s%ld", k ? "," : "", (long) ((char *) s_inv_ev.st[i].pc[k] - (char *) inv_cb));
        fprintf(stderr, "]}");
    }
    fprintf(stderr, "]}\n");
    memset(&s_inv_ev, 0, sizeof s_inv_ev);
    s_inv_ev.on = 1;
}

/* --inval-script: a line a step, `patch STATE`, `theme MSG`, `tap X Y`, `drag X0 Y0 X1 Y1 FRAMES` (document px)
 * or `frames N`; each settled (at most 60 frames) and then checked against a full redraw. */
static int inv_script(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "--inval-script: cannot read %s\n", path); return 3; }
    static char line[1 << 16];
    lumilang_report_t rep = { 0 };
    lv_area_t bb;
    uint64_t off;
    inv_redraw(&bb, &off);
    memset(&s_inv_ev, 0, sizeof s_inv_ev);
    s_inv_ev.on = 1;
    for (int step = 0; fgets(line, sizeof line, f); step++) {
        line[strcspn(line, "\n")] = 0;
        char kind[16] = "";
        int x0, y0, x1, y1, n;
        sscanf(line, "%15s", kind);
        const char *arg = line + strlen(kind) + (line[strlen(kind)] == ' ');
        if (!strcmp(kind, "patch")) {
            ph_patch(arg, NULL, &rep);
        } else if (!strcmp(kind, "theme")) {
            apply_theme(arg, "after");
        } else if (!strcmp(kind, "tap") && sscanf(arg, "%d %d", &x0, &y0) == 2) {
            touch_set(DEV(x0), DEV(y0), 1);
            ph_frame();
            ph_frame();
            touch_set(DEV(x0), DEV(y0), 0);
        } else if (!strcmp(kind, "drag") && sscanf(arg, "%d %d %d %d %d", &x0, &y0, &x1, &y1, &n) == 5 && n > 0) {
            touch_set(DEV(x0), DEV(y0), 1);
            ph_frame();
            for (int k = 1; k <= n; k++) {
                touch_set(DEV(x0 + (x1 - x0) * k / n), DEV(y0 + (y1 - y0) * k / n), 1);
                ph_frame();
            }
            touch_set(DEV(x1), DEV(y1), 0);
        } else if (!strcmp(kind, "frames") && sscanf(arg, "%d", &n) == 1) {
            for (int k = 0; k < n; k++) ph_frame();
            inv_step_end(step, kind);
            continue;
        } else {
            fprintf(stderr, "--inval-script: not a step: %.80s\n", line);
            fclose(f);
            return 2;
        }
        inv_settle(60);
        inv_step_end(step, kind);
    }
    fclose(f);
    s_inv_ev.on = 0;
    return 0;
}
#endif
