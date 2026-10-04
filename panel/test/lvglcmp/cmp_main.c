/*
 * lvglcmp — what does a server-driven screen cost against the same screen
 * written by hand?
 *
 * Two binaries are built from this file. Both link the same real LVGL, at the
 * target's own CONFIG_LV_* block, into the same lump-of-memory display, and
 * both end by writing the same framebuffer out. The only difference is which
 * arm is linked (see cmp_arm.h):
 *
 *   cmp.lumilang   panel/main/lumilang.c parses a LumiLang document and builds the tree
 *   cmp.raw     the same tree, written out as lv_*() calls
 *
 * The rule the whole exercise rests on: **the framebuffers must be identical,
 * byte for byte**. If a pixel differs the two arms did not draw the same
 * screen and no ratio taken off them means anything. --fb writes the raw RGB
 * so a hash can say so without a decoder in the loop; --png is for eyes.
 *
 * Everything here is deliberately shared between the arms, so that a
 * difference in any figure is a difference in the arm and not in the harness.
 */
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "lv_sysmon_neutralize.h"

/* NOT panel/test/lvmock. The mock is a unit-test fixture for lumilang.c's own
 * arithmetic and it charges a flat 256 bytes a widget, does no layout and
 * does no rasterisation - about 93% of a real render is simply absent from
 * it. Measured, same code, same input, when lumilang.c parsed with cJSON: its
 * lookups were 3.3% of a render against real LVGL and 28.5% against the mock,
 * at the same absolute cost.
 * One of those numbers sends you to the wrong file with a citation.
 *
 * Real LVGL's lvgl.h defines LVGL_VERSION_MAJOR (lv_version.h); the mock's
 * does not, so an include path that resolved to the mock stops the build
 * here rather than producing a plausible number. build.py and run.py carry
 * the link-time and run-time halves of the same refusal. */
#if !defined(LVGL_VERSION_MAJOR)
#error "lvglcmp is linked against something that is not real LVGL (no LVGL_VERSION_MAJOR). \
A benchmark against panel/test/lvmock has a fictional denominator: it fakes away the \
layout and the style cascade, which are most of a render. Point -I at \
panel/managed_components/lvgl__lvgl or $LVGL_DIR."
#endif

#include "cmp_arm.h"
#include "cmp_heap.h"
#include "esp_timer.h"
#include "png_write.h"

void cmp_dump_tree(void);
uint64_t cmp_tree_geometry(void);

/* ------------------------------------------------------------- display */

static uint8_t *s_rgb;                 /* the "panel": w*h*3, top row first */
static int s_w, s_h;
static lv_display_t *s_disp;
static void *s_buf;

/* Byte-for-byte the conversion plugin/host/render/host_render.c does, so a
 * frame off this harness and a frame off the tier-2 renderer are the same
 * picture of the same screen. LVGL hands back LV_COLOR_DEPTH 16; the 5/6-bit
 * to 8-bit expansion replicates the high bits, which is what a panel does. */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    int aw = (int) lv_area_get_width(area);
    for (int y = area->y1; y <= area->y2; y++) {
        const uint16_t *src = (const uint16_t *) px + (size_t) (y - area->y1) * aw;
        for (int x = area->x1; x <= area->x2; x++) {
            uint16_t v = src[x - area->x1];
            uint8_t r = (uint8_t) ((v >> 11) & 0x1f);
            uint8_t g = (uint8_t) ((v >> 5) & 0x3f);
            uint8_t b = (uint8_t) (v & 0x1f);
            uint8_t *o = s_rgb + ((size_t) y * s_w + x) * 3;
            o[0] = (uint8_t) ((r << 3) | (r >> 2));
            o[1] = (uint8_t) ((g << 2) | (g >> 4));
            o[2] = (uint8_t) ((b << 3) | (b >> 2));
        }
    }
    lv_display_flush_ready(disp);
}

static uint32_t tick_cb(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static void display_open(int w, int h)
{
    s_w = w;
    s_h = h;
    s_rgb = cmp_heap_untracked_zeroed((size_t) w * h, 3);
    s_buf = cmp_heap_untracked((size_t) w * h * 2);
    /* This harness exists partly to tell a clean refusal from a crash, so it
     * must not be a source of crashes it cannot distinguish from an arm's.
     * A NULL here is the harness failing, said in those words. */
    if (!s_rgb || !s_buf) {
        fprintf(stderr, "lvglcmp: no memory for a %dx%d framebuffer "
                        "(this is the harness, not an arm)\n", w, h);
        exit(5);
    }
    s_disp = lv_display_create(w, h);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_set_buffers(s_disp, s_buf, NULL, (uint32_t) w * h * 2,
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_default(s_disp);
    /* lv_display_create() itself shows lv_sysmon's own label whenever
     * LV_USE_PERF_MONITOR is on (lv_sysmon_neutralize.h, @req UI-33) - its
     * printed FPS/CPU numbers depend on how many ticks each arm took to
     * reach a scenario, which the two arms do not do identically, so the
     * label painted two different digests into an otherwise pixel-
     * identical pair. Neutralized here, once, for both arms alike. */
    lv_sysmon_neutralize(s_disp);
}

/* ---------------------------------------------------------------- pool */

/* The LVGL pool is the second scarce thing on this board (96 KB of internal
 * DRAM, CONFIG_LV_MEM_SIZE_KILOBYTES), and a single high-water number is the
 * least interesting thing about it. Every sample carries the four figures
 * lv_mem_monitor() has: what is used, what the high-water mark is, how
 * fragmented the free space is, and how big the largest free block still is.
 * A pool with 40 KB free and no contiguous 2 KB refuses a render anyway. */
static void pool(const char *tag)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    printf("@@POOL {\"tag\":\"%s\",\"used\":%u,\"free\":%u,\"max_used\":%u,"
           "\"biggest\":%u,\"total\":%u,\"frag_pct\":%u,\"used_cnt\":%u}\n",
           tag, (unsigned) (m.total_size - m.free_size), (unsigned) m.free_size,
           (unsigned) m.max_used, (unsigned) m.free_biggest_size,
           (unsigned) m.total_size, (unsigned) m.frag_pct,
           (unsigned) m.used_cnt);
    fflush(stdout);
}

/* The system heap, which on the target is ESP internal DRAM and is where
 * everything the pool does not hold lives: lumilang.c's retained document (the
 * luminode trees a refused render is undone from), whatever the raw arm keeps. glibc's mallinfo2 is a point sample of exactly that, in the
 * process, with no tool under it - which is what makes it cheap enough to
 * take at every step.
 *
 * BOTH counters, and this is not tidiness. `uordblks` is the main arena only:
 * glibc serves anything past M_MMAP_THRESHOLD (128 KB by default) with mmap
 * and counts it in `hblkhd` instead, so a figure that reported `uordblks`
 * alone would be blind to exactly the large allocations a harness makes for
 * itself. `total` is the sum and is what a delta should be taken on; the two
 * are printed separately so a reader can see WHICH of them moved, and the
 * report leans on that: the document-generation buffers this harness holds
 * are mmap'd and constant, and `mmapped` staying flat across a render is the
 * evidence for that rather than an assertion about it. */
/* The exact figure, from cmp_heap.c's wrapped allocator: what this harness's
 * own code holds right now, and the highest it went since the last mark. The
 * peak is the number that sizes a product - a render parses a new document
 * before it frees the old one, so the endpoint is not the maximum - and it is
 * counted rather than sampled, so it cannot be missed by looking at the wrong
 * moment. */
static void heap(const char *tag)
{
    cmp_heap_t h;
    cmp_heap_read(&h);
    printf("@@RAM {\"tag\":\"%s\",\"live\":%zu,\"peak\":%zu,\"allocs\":%zu}\n",
           tag, h.live, h.peak, h.calls);
    struct mallinfo2 mi = mallinfo2();
    printf("@@HEAP {\"tag\":\"%s\",\"used\":%zu,\"arena_used\":%zu,"
           "\"mmapped\":%zu,\"blocks\":%zu,\"arena\":%zu}\n",
           tag, (size_t) mi.uordblks + (size_t) mi.hblkhd,
           (size_t) mi.uordblks, (size_t) mi.hblkhd,
           (size_t) mi.hblks + (size_t) mi.ordblks, (size_t) mi.arena);
    fflush(stdout);
}

/* ------------------------------------------------- the measured regions */

/* Each of the three is its own named, never-inlined function so that
 * callgrind's --toggle-collect can be pointed at one operation rather than at
 * a process. The profiling skill asks for exactly this and it is the
 * difference between "50 renders" and "50 renders plus a start-up". */
__attribute__((noinline)) static void bench_build(void)
{
    arm_build();
}

__attribute__((noinline)) static void bench_update(int step)
{
    arm_update(step);
}

__attribute__((noinline)) static void bench_scroll(int px)
{
    arm_scroll(px);
}

static void settle(int64_t to_ms);

/* Frames with nothing changed by anyone: what a screen costs at rest, the
 * timers a `tick` reader keeps running included. */
__attribute__((noinline)) static void bench_idle(int frames)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    settle(now_ms + (int64_t) frames * 33);
}

__attribute__((noinline)) static void bench_swap(cmp_screen_t to, int n)
{
    arm_swap(to, n);
}

/* A frame, drawn. Separated from the build because they are different
 * questions: building the tree is the arm's cost, drawing it is LVGL's, and
 * the drawing is identical between the arms by construction (identical
 * framebuffers is the premise). */
__attribute__((noinline)) static void bench_draw(void)
{
    lv_refr_now(s_disp);
}

/* A second, separately named wrapper around the same call, for the one
 * scenario whose measurement IS the draw. @req UI-22
 *
 * It is not a duplicate for want of a parameter. `--toggle-collect` names a
 * function, and callgrind sums every entry into it, so pointing the toggle at
 * `bench_draw` in an op that also draws once after the build would charge the
 * build's full-screen frame to the scroll frame being measured. One name per
 * region is the only way to keep a region a region - the same reason
 * `bench_build`, `bench_update` and `bench_scroll` are three functions with
 * one line each.
 *
 * `noipa` on top of `noinline`, and it is not belt and braces. This body is
 * byte-identical to bench_draw()'s, so -Os folds the two into one address
 * (`-fipa-icf`) and `--toggle-collect=bench_overlay_draw` then names a symbol
 * that no longer exists as a distinct function: callgrind collects nothing and
 * reports a region of zero, silently. Measured here on 2026-09-06 - both
 * symbols at 0x9275 in `nm` output, and a PROGRAM TOTALS line with a `.` in
 * it. `noipa` keeps them apart. A one-line wrapper whose whole job is to be a
 * name has to be allowed to keep its name. */
__attribute__((noinline, noipa)) static void bench_overlay_draw(void)
{
    lv_refr_now(s_disp);
}

/* ------------------------------------------------------ the sheet shape ---
 *
 * @req UI-22
 *
 * What the settings sheet is, reduced to the four properties that decide what
 * a frame of it costs: full-screen, fully opaque, on **lv_layer_top()**, and
 * scrollable with more content than fits. `panel/main/ui_settings.c` builds
 * exactly this and then renders a LumiLang document into it.
 *
 * It is built here, in the file both arms carry identically, rather than in
 * either arm: this scenario is not about what a renderer costs. It is about
 * what LVGL does with a top-layer overlay, which is to draw the active screen
 * underneath it for every invalid area however opaque the overlay is -
 * `lv_refr_get_top_obj()` is asked about the active screen alone and the top
 * layer is then drawn unconditionally (LVGL v9.4.0, `src/core/lv_refr.c`).
 * The two scenarios that use this differ in one flag and the difference
 * between their instruction counts is that second render.
 *
 * `list-scroll` does not answer this and cannot: it toggles on `bench_scroll`,
 * which is the arm moving a container, and a scroll never re-enters a
 * renderer's tree building at all. The cost being hunted here is entirely
 * inside `lv_refr_now()`. */
#define SHEET_ROWS   13         /* what the shipped settings document has */
#define SHEET_ROW_H  40

static lv_obj_t *sheet_build(void)
{
    lv_obj_t *o = lv_obj_create(lv_layer_top());
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(o, lv_pct(100), lv_pct(100));
    lv_obj_align(o, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x11161c), LV_PART_MAIN);
    lv_obj_set_style_pad_all(o, 6, 0);
    lv_obj_set_style_pad_row(o, 6, 0);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(o, LV_DIR_VER);

    for (int i = 0; i < SHEET_ROWS; i++) {
        lv_obj_t *row = lv_obj_create(o);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(row, lv_pct(100), SHEET_ROW_H);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x1c2430), LV_PART_MAIN);
    }
    return o;
}

/* ------------------------------------------------- the region postcondition */

/* Did the region just measured leave a layout pass owing?
 *
 * This is the third guard in this file and it closes the same class of hole
 * as the other two. The `#error` above stops a run whose renderer is a mock;
 * run.py stops one whose framebuffers disagree. Both exist because a
 * measurement that can silently compare two different things eventually
 * will. This one stops a run whose arms did not stop in the same place.
 *
 * The hole it closes cost a report. `lumilang_render()` calls
 * `lv_obj_update_layout()` before it returns, so LVGL's layout pass falls
 * INSIDE the region `--toggle-collect` measures. An arm written by hand
 * against the LVGL API never calls it - there is no reason to - and leaves
 * the same pass to the first `lv_timer_handler()`, which happens in
 * `settle()` below and is inside no region at all. The two arms then read
 * 37% apart on a build while doing the same work, and *nothing in the output
 * says so*: both framebuffers still match, both tree dumps still match,
 * every other guard still passes. Measured at grid/60: 6,533,228 instructions
 * on one side of the boundary and zero on the other, against a headline delta
 * of 4,384,619.
 *
 * So the region carries its own postcondition, and it is this: **the tree an
 * arm leaves behind is the tree it will draw.** Hash every rectangle, run the
 * layout the arm may or may not already have run, hash again. If a rectangle
 * moved, that arm deferred work past the boundary and every instruction count
 * taken off that region is a count of a different operation from the other
 * arm's.
 *
 * It is a refusal and not a warning, for the same reason the mock check is an
 * `#error`: a plausible number nobody can see is wrong is worse than no
 * number. An arm that trips this is fixed by finishing its layout before it
 * returns - which is what a renderer does anyway, because the caller expects
 * a screen it can measure.
 *
 * ---- What this guard does NOT see, and it has already cost two agents a day
 *
 * `layout_owed:0` is a claim about *geometry* and nothing else. It says every
 * rectangle in the tree is where it will be drawn. It cannot see a deferred
 * layout WALK that moves nothing: `lv_obj_update_layout()` can descend into
 * `layout_update_core`, visit +52 objects, run their layout callbacks and
 * leave every single coordinate unchanged - and this hashes coordinates, so
 * both hashes match and the region reports settled.
 *
 * Two claims, and only the second is the one answered here:
 *
 *   "no layout ran after the region"            <- NOT what this says
 *   "a layout ran and moved nothing"            <- what this says
 *
 * The instructions of that walk are real and they are outside the region. It
 * does not bias a lumilang-vs-raw ratio, because the walk is identical in both
 * arms - same tree, same widgets, same callbacks - so it cancels. What it
 * does do is make "the region is settled" read as "the region contains all
 * the layout work", which is a stronger statement than the hash supports, and
 * two agents spent a day producing contradictory absolute figures before
 * anyone noticed that was the gap.
 *
 * So: trust `layout_owed:0` for a ratio between the arms. Do not read it as a
 * licence to quote an absolute Ir figure as "the whole cost of the operation"
 * - for that, the object count either side of the boundary has to be checked
 * too, and this does not check it.
 */
static void region_settled(const char *op)
{
    uint64_t before = cmp_tree_geometry();
    lv_obj_t *scr = lv_screen_active();
    if (scr) lv_obj_update_layout(scr);
    uint64_t after = cmp_tree_geometry();
    printf("@@REGION {\"op\":\"%s\",\"layout_owed\":%d}\n",
           op, before != after ? 1 : 0);
    fflush(stdout);
    if (before == after) return;
    fprintf(stderr,
        "lvglcmp: the '%s' region left layout owing - a rectangle moved when\n"
        "         lv_obj_update_layout() was run after it returned. The other\n"
        "         arm may do that layout inside its region, in which case the\n"
        "         two instruction counts are counts of different operations\n"
        "         and no ratio between them means anything. Finish the layout\n"
        "         inside %s before returning.\n", op, op);
    exit(6);
}

static void settle(int64_t to_ms)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    for (int64_t t = now_ms; t < to_ms; t += 16) {
        host_clock_set_us((t + 16 < to_ms ? t + 16 : to_ms) * 1000);
        lv_timer_handler();
    }
}

/* -------------------------------------------------------------- driver */

static void usage(void)
{
    fprintf(stderr,
        "usage: cmp --screen value|grid|list [--n N] [--size WxH]\n"
        "           [--op build|update|scroll|idle|swap|cycle|ladder|sheet|\n"
        "                 sheet-covered] [--iters K]\n"
        "           [--cycles K] [--scroll PX] [--fb FILE] [--png FILE] [--tree]\n"
        "           [--swap-to value|grid|list] [--swap-n N]\n"
        "           [--doc FILE] [--state-file FILE] [--state2-file FILE]\n"
        "           [--scroll-id ID] [--hoist]\n"
        "           [--dump-doc FILE]\n");
}

static cmp_screen_t screen_of(const char *s)
{
    if (!strcmp(s, "value")) return SCREEN_VALUE;
    if (!strcmp(s, "grid"))  return SCREEN_GRID;
    if (!strcmp(s, "list"))  return SCREEN_LIST;
    fprintf(stderr, "no screen '%s'\n", s);
    exit(2);
}

/* ------------------------------------------ the operations, one per name ---
 *
 * An `--op` whose body is more than a call is a function of its own rather
 * than another arm of one `if` chain inside main(). That chain was 164 lines
 * at CCN 52 before UI-22 needed a sixth operation in it, which is a shape
 * that only ever grows: every new question this harness learns to ask is
 * charged to the one function everybody reads first. The bodies below are
 * moved, not rewritten. */
static void run_cycle(int cycles)
{
    /* Does the pool come back? Build, tear down, repeat. A mark that creeps
     * across identical cycles is a leak into the pool, and it matters more
     * than any instruction count. Fragmentation is sampled at the same points
     * because that is the other thing that degrades with uptime and does not
     * show in a used-bytes figure. */
    for (int i = 0; i < cycles; i++) {
        bench_build();
        region_settled("build");
        settle(1000);
        bench_draw();
        printf("@@CYCLE {\"i\":%d,\"phase\":\"up\"}\n", i);
        pool("up");
        heap("up");
        arm_teardown();
        /* A deleted object is not freed until LVGL's deleted-object list is
         * processed, which happens in lv_timer_handler(). Without this the
         * "down" sample would report the tree still resident and every cycle
         * would look like a leak. */
        settle((int64_t) (i + 2) * 1000);
        printf("@@CYCLE {\"i\":%d,\"phase\":\"down\"}\n", i);
        pool("down");
        heap("down");
    }
}

static void run_ladder(cmp_screen_t screen, int n)
{
    /* The practical ceiling: keep building the same screen at larger N until
     * the arm cannot. Reported as the largest N that came up. */
    for (int k = 1; k <= n; k++) {
        arm_prepare(screen, k);
        bench_build();
        settle(1000);
        bench_draw();
        printf("@@LADDER {\"n\":%d,\"nodes\":%d}\n", k, arm_nodes());
        pool("ladder");
        arm_teardown();
        settle((int64_t) (k + 2) * 1000);
    }
}

/* One frame of a scroll on a full-screen opaque overlay, with the app
 * underneath either drawn or hidden. @req UI-22
 *
 * The screen the caller built is the app; sheet_build() is the sheet over it.
 * Everything is drawn once and settled, so the invalid list is empty and the
 * frame that follows is one frame and not a backlog. Then the sheet is
 * scrolled - a real scroll of a real scrollable, which is what makes the whole
 * viewport dirty - and bench_overlay_draw() renders exactly that.
 *
 * Nothing is settled between the scroll and the draw, and that is deliberate:
 * settle() runs lv_timer_handler(), which would draw the frame outside the
 * region and leave the region measuring an empty invalid list. lv_refr_now()
 * runs the owed layout itself.
 *
 * `cover` hides THE SCREEN'S CHILDREN and not the screen, because that is what
 * panel/main/ui_settings.c chooses to do (v9.4.0's NULL deref on a parentless
 * remove_flag, fixed upstream in v9.6.0, lvgl/lvgl#10104). Modelling the
 * screen-hide anyway would measure a saving this panel has not adopted. */
static void run_sheet(int scroll_px, int cover)
{
    lv_obj_t *sheet = sheet_build();
    settle(2000);
    pool("sheet");
    heap("sheet");
    bench_draw();
    if (cover) {
        lv_obj_t *scr = lv_screen_active();
        uint32_t kids = lv_obj_get_child_count(scr);
        for (uint32_t i = 0; i < kids; i++) {
            lv_obj_add_flag(lv_obj_get_child(scr, (int32_t) i),
                            LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_scroll_by(sheet, 0, -scroll_px, LV_ANIM_OFF);
    bench_overlay_draw();
    pool("scrolled");
    heap("scrolled");
}

/* The options that name a file or a node, into files[] in usage() order; false for any other. */
static bool file_arg(const char *a, const char *v, const char *files[4])
{
    static const char *const names[4] = { "--doc", "--state-file", "--state2-file", "--scroll-id" };
    for (int k = 0; k < 4; k++) {
        if (!strcmp(a, names[k])) { files[k] = v; return true; }
    }
    return false;
}

static void run_idle(int frames)
{
    bench_idle(frames);
    pool("idled");
    heap("idled");
}

static void apply_files(const char *files[4])
{
    if (files[0] || files[1]) arm_set_files(files[0], files[1]);
    if (files[2]) arm_set_state2(files[2]);
    if (files[3]) arm_set_scroll_id(files[3]);
}

int main(int argc, char **argv)
{
    const char *screen_s = "value", *fb = NULL, *png = NULL, *op = "build";
    int n = 12, w = 480, h = 320, iters = 1, cycles = 10, scroll_px = 40, tree = 0;
    const char *swap_to = "grid", *files[4] = { NULL };   /* file_arg()'s */
    int swap_n = 24, hoist = 0;
    const char *dump_doc = NULL;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--screen") && i + 1 < argc)      screen_s = argv[++i];
        else if (!strcmp(a, "--n") && i + 1 < argc)      n = atoi(argv[++i]);
        else if (!strcmp(a, "--op") && i + 1 < argc)     op = argv[++i];
        else if (!strcmp(a, "--iters") && i + 1 < argc)  iters = atoi(argv[++i]);
        else if (!strcmp(a, "--cycles") && i + 1 < argc) cycles = atoi(argv[++i]);
        else if (!strcmp(a, "--scroll") && i + 1 < argc) scroll_px = atoi(argv[++i]);
        else if (!strcmp(a, "--fb") && i + 1 < argc)     fb = argv[++i];
        else if (!strcmp(a, "--png") && i + 1 < argc)    png = argv[++i];
        else if (!strcmp(a, "--tree"))                  tree = 1;
        else if (!strcmp(a, "--swap-to") && i + 1 < argc) swap_to = argv[++i];
        else if (!strcmp(a, "--swap-n") && i + 1 < argc)  swap_n = atoi(argv[++i]);
        else if (i + 1 < argc && file_arg(a, argv[i + 1], files)) i++;
        else if (!strcmp(a, "--hoist"))                  hoist = 1;
        else if (!strcmp(a, "--dump-doc") && i + 1 < argc) dump_doc = argv[++i];
        else if (!strcmp(a, "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &w, &h) != 2) { usage(); return 2; }
        } else { usage(); return 2; }
    }
    cmp_screen_t screen = screen_of(screen_s);

    heap("pre_lv");
    lv_init();
    lv_tick_set_cb(tick_cb);
    display_open(w, h);
    host_clock_set_us(0);
    pool("boot");
    heap("boot");

    /* The fixed cost, on its own. A hand-written screen sets up its styles
     * once and a renderer initialises its fonts and theme once; both are paid
     * before any screen exists and neither is a per-screen cost, so they are
     * measured here rather than inside the first build. */
    arm_init();
    pool("init");
    heap("init");

    arm_set_hoist(hoist != 0);
    apply_files(files);
    arm_prepare(screen, n);
    heap("prepared");
    /* From here the peak is this run's operations, not the fixture's. */
    cmp_heap_mark();

    if (dump_doc) {
        /* Written after arm_prepare() and before anything is built, so what
         * lands on disk is exactly the bytes this run renders. */
        const char *d = arm_document();
        if (d) {
            FILE *f = fopen(dump_doc, "w");
            if (f) { fputs(d, f); fclose(f); }
        }
    }

    printf("@@ARM {\"arm\":\"%s\",\"screen\":\"%s\",\"n\":%d,\"w\":%d,\"h\":%d,"
           "\"op\":\"%s\",\"iters\":%d}\n", arm_name(), screen_s, n, w, h, op, iters);

    if (!strcmp(op, "cycle")) {
        run_cycle(cycles);
    } else if (!strcmp(op, "ladder")) {
        run_ladder(screen, n);
    } else {
        bench_build();
        /* Before settle(), and that ordering is the whole point: settle()
         * runs lv_timer_handler(), which would do any owed layout and erase
         * the evidence. */
        region_settled("build");
        settle(1000);
        pool("built");
        heap("built");
        bench_draw();
        pool("drawn");

        if (!strcmp(op, "update")) {
            for (int i = 0; i < iters; i++) bench_update(i + 1);
            region_settled("update");
            settle(2000);
            pool("updated");
            heap("updated");
            bench_draw();
        } else if (!strcmp(op, "idle")) {
            run_idle(iters);
        } else if (!strcmp(op, "swap")) {
            /* The peak is reset immediately before, so what comes back is the
             * high-water of the swap alone - which for a renderer that parses
             * the incoming document before releasing the outgoing one is
             * strictly higher than either screen's resting cost. */
            cmp_heap_mark();
            bench_swap(screen_of(swap_to), swap_n);
            settle(2000);
            pool("swapped");
            heap("swapped");
            bench_draw();
        } else if (!strcmp(op, "scroll")) {
            for (int i = 0; i < iters; i++) bench_scroll(scroll_px);
            region_settled("scroll");
            settle(2000);
            pool("scrolled");
            heap("scrolled");
            bench_draw();
        } else if (!strncmp(op, "sheet", 5)) {
            run_sheet(scroll_px, !strcmp(op, "sheet-covered"));
        }
        printf("@@NODES {\"nodes\":%d}\n", arm_nodes());
    }

    pool("end");
    heap("end");
    if (tree) cmp_dump_tree();

    if (fb) {
        FILE *f = fopen(fb, "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", fb); return 4; }
        fwrite(s_rgb, 3, (size_t) s_w * s_h, f);
        fclose(f);
        printf("@@FB {\"path\":\"%s\",\"bytes\":%zu}\n", fb,
               (size_t) s_w * s_h * 3);
    }
    if (png && !png_write_rgb(png, s_rgb, s_w, s_h)) {
        fprintf(stderr, "cannot write %s\n", png);
        return 4;
    }
    fflush(stdout);
    return 0;
}
