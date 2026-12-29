/*
 * lvglcmp — what does a server-driven screen cost against the same screen
 * written by hand?
 *
 * Two binaries are built from this file against the same real LVGL; only the
 * arm linked differs (cmp_arm.h): cmp.lumilang parses a LumiLang document with
 * lumilang/engine/lumilang.c, cmp.raw writes the same tree as lv_*() calls.
 *
 * The framebuffers must be identical byte for byte, or the arms drew
 * different screens and no ratio means anything (--fb writes the raw RGB).
 * Everything else is shared, so a difference in a figure is the arm's.
 */
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

/* NOT panel/test/lvmock: it charges a flat 256 bytes a widget and does no
 * layout or rasterisation (about 93% of a real render), so a share taken
 * against it is fictional (cJSON lookups: 3.3% on real LVGL, 28.5% on the
 * mock). Real lvgl.h defines LVGL_VERSION_MAJOR, the mock's does not; build.py
 * and suite.py carry the link-time and run-time halves of this refusal. */
#if !defined(LVGL_VERSION_MAJOR)
#error "lvglcmp is linked against something that is not real LVGL (no LVGL_VERSION_MAJOR). \
A benchmark against panel/test/lvmock has a fictional denominator: it fakes away the \
layout and the style cascade, which are most of a render. Point -I at \
panel/managed_components/lvgl__lvgl or $LVGL_DIR."
#endif

#include "cmp_arm.h"
#include "cmp_heap.h"
#include "cmp_peak.h"

/* Linked into the suite's binaries only (build.py); without it no @@BOTH line is printed. */
int cmp_peak_read(cmp_both_t *out) __attribute__((weak));
#include "touch_pointer.h"
#include "esp_timer.h"
#include "png_write.h"
#include "fb_format.h"

void cmp_dump_tree(void);
uint64_t cmp_tree_geometry(void);

/* ------------------------------------------------------------- display */

static uint8_t *s_rgb;                 /* the "panel": w*h*3, top row first */
static int s_w, s_h;
static lv_display_t *s_disp;
static void *s_buf;
static int s_flushes;                  /* what the display flushed: a frame that flushes nothing has nothing left to draw */

/* host_render.c's conversion (fb_format.h): this harness's frame and the tier-2 renderer's are the same picture. */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    fb_flush(LV_COLOR_FORMAT_NATIVE, area, px, s_rgb, s_w, 3);
    s_flushes++;
    lv_display_flush_ready(disp);
}

static uint32_t tick_cb(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

#define BANDS 8   /* --bands: the display is drawn in eighths, only where something changed, as a board without a frame buffer does */

static void display_open(int w, int h, bool bands)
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
    lv_display_set_buffers(s_disp, s_buf, NULL, (uint32_t) w * h * 2 / (bands ? BANDS : 1),
                           bands ? LV_DISPLAY_RENDER_MODE_PARTIAL : LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_default(s_disp);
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

/* The system heap (ESP internal DRAM on the target) by glibc's mallinfo2.
 * BOTH counters: `uordblks` is the main arena only, and glibc serves anything
 * past 128 KB by mmap into `hblkhd`, so one alone is blind to the harness's
 * large buffers. `total` is their sum, the figure a delta is taken on;
 * `mmapped` staying flat across a render shows those buffers are constant. */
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
    cmp_both_t both;
    if (cmp_peak_read && cmp_peak_read(&both))
        printf("@@BOTH {\"tag\":\"%s\",\"heap\":%zu,\"pool\":%zu,\"peak\":%zu}\n", tag, both.heap, both.pool, both.peak);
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
    arm_frame();
}

/* The first frame of a built screen, and a frame of it drawn again whole: the two ops (`draw`, `redraw`) that price what
 * LVGL's draw of a widget costs, one name each for the reason below. @req UI-124 */
__attribute__((noinline, noipa)) static void bench_first_draw(void)
{
    arm_frame();
}

__attribute__((noinline, noipa)) static void bench_redraw(void)
{
    lv_obj_invalidate(lv_screen_active());
    arm_frame();
}

/* bench_draw() under a second name, for the scenario whose measurement IS the
 * draw: toggling bench_draw there would charge the build's frame to the
 * scroll. @req UI-22
 *
 * `noipa` as well as `noinline`: the bodies are identical, -Os folds them
 * (`-fipa-icf`) into one address, and the toggle then names a symbol that no
 * longer exists and reports a region of zero, silently (seen 2026-09-06). */
__attribute__((noinline, noipa)) static void bench_overlay_draw(void)
{
    arm_frame();
}

/* ------------------------------------------------------------- touch --- */

/* A gesture as one pointer sample a frame. The grammar, steps split by ';': `down X Y`, `move X Y N` (N frames on a line from
 * where the finger is), `hold N`, `up`, `wait N` (N frames with the finger up). Parsed before any region, so the region is
 * the input path and the frames it causes and nothing else. */
enum { TOUCH_FRAMES_MAX = 128, TOUCH_SETTLE_MAX = 90 };
#define TRANSITION_SKIP_US 1000000   /* past any transition a document or LVGL runs */
#define FRAME_US 33000   /* LV_DEF_REFR_PERIOD: the panel refreshes, and the pointer is read, every 33 ms */

typedef struct { int32_t x, y; bool down; } touch_frame_t;
typedef struct { touch_frame_t frames[TOUCH_FRAMES_MAX]; int count; } touch_script_t;

static touch_script_t s_touch, s_touch_before;
static touch_frame_t s_touch_seed;   /* where a gesture starts: the lead-in's last sample, so `move` goes on from the finger */
static int s_touch_tail, s_touch_flushes;

static bool touch_add(touch_script_t *script, int32_t x, int32_t y, bool down)
{
    if (script->count == TOUCH_FRAMES_MAX) return false;
    script->frames[script->count++] = (touch_frame_t) { x, y, down };
    return true;
}

static bool touch_step(touch_script_t *script, const char *step)
{
    int x, y, count;
    touch_frame_t at = script->count ? script->frames[script->count - 1] : s_touch_seed;
    if (sscanf(step, " down %d %d", &x, &y) == 2) return touch_add(script, x, y, true);
    if (sscanf(step, " move %d %d %d", &x, &y, &count) == 3 && count > 0) {
        for (int frame = 1; frame <= count; frame++)
            if (!touch_add(script, at.x + (x - at.x) * frame / count, at.y + (y - at.y) * frame / count, true)) return false;
        return true;
    }
    if (sscanf(step, " hold %d", &count) == 1 || sscanf(step, " wait %d", &count) == 1) {
        bool held = strstr(step, "hold") != NULL;
        for (int frame = 0; frame < count; frame++)
            if (!touch_add(script, at.x, at.y, held)) return false;
        return true;
    }
    return strstr(step, "up") && touch_add(script, at.x, at.y, false);
}

/* False for a gesture that is none, or longer than TOUCH_FRAMES_MAX frames. */
static bool touch_parse(const char *gesture, touch_script_t *script)
{
    char steps[512];
    snprintf(steps, sizeof steps, "%s", gesture ? gesture : "");
    for (char *step = strtok(steps, ";"); step; step = strtok(NULL, ";"))
        if (!touch_step(script, step)) return false;
    return true;
}

static void frame_step(void)
{
    host_clock_advance_us(FRAME_US);
    lv_timer_handler();
}

static void touch_play(const touch_script_t *script)
{
    for (int frame = 0; frame < script->count; frame++) {
        touch_pointer_set(script->frames[frame].x, script->frames[frame].y, script->frames[frame].down);
        frame_step();
    }
}

/* Frames after the gesture or the change, each a jump of the clock past any transition (a pressed look easing back, a value
 * easing) so the final picture draws at once and the transition itself is skipped, until one frame flushes nothing and no
 * animation runs. */
static int s_eased;   /* --eased: settle on 33 ms frames, a throw or a sweep to a row being motion, not a transition */

static int touch_settle(void)
{
    int frames = 0, flushes;
    do {
        flushes = s_flushes;
        if (s_eased) host_clock_advance_us(FRAME_US);
        else host_clock_advance_us(TRANSITION_SKIP_US);
        lv_timer_handler();
        frames++;
    } while ((s_flushes != flushes || lv_anim_count_running()) && frames < TOUCH_SETTLE_MAX);
    return frames;
}

/* A value change and the frame it causes, with its transition skipped (touch_settle()), and a run of them: the redraw a changing
 * arc or bar costs. @req CAP-3 */
__attribute__((noinline, noipa)) static void bench_change(int step)
{
    arm_update(step);
    arm_frame();
    touch_settle();
}

__attribute__((noinline, noipa)) static void bench_sweep(int frames)
{
    for (int step = 1; step <= frames; step++) bench_change(step);
}

__attribute__((noinline, noipa)) static void bench_touch(void)
{
    int flushes = s_flushes;
    touch_play(&s_touch);
    s_touch_tail = touch_settle();
    s_touch_flushes = s_flushes - flushes;
}

/* One frame of a steady drag on a long list, a region each, so callgrind's --dump-after gives every frame its own count. */
__attribute__((noinline, noipa)) static void bench_fling_frame(void)
{
    frame_step();
}

/* A value changes while the screen runs, and the frame that shows it: a region each, as above. */
__attribute__((noinline, noipa)) static void bench_step(int step)
{
    arm_update(step);
    frame_step();
}

/* ------------------------------------------------- the region postcondition */

/* Did the region just measured leave a layout pass owing?
 *
 * lumilang_load() runs lv_obj_update_layout() inside the region; a hand-written
 * arm leaves it to the first lv_timer_handler(), outside every region, so the
 * arms read 37% apart on a build (grid/60) with matching framebuffers. Hash
 * every rectangle, run the layout, hash again: one that moved is deferred
 * work, and the run is refused.
 *
 * Geometry only: a layout walk that moves nothing passes. Trust
 * `layout_owed:0` for a ratio between the arms, never for an absolute Ir. */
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
        "usage: cmp --screen value|grid|list|scale41|knurl121|arc|bar|slider|buttons|page|page-snap|mixed|list-text|list-rich|table-text\n"
        "           [--n N] [--size WxH]\n"
        "           [--op build|draw|redraw|update|change|sweep|touch|fling|scroll|idle|steps|swap|cycle|ladder|\n"
        "                 sheet|sheet-covered] [--iters K]\n"
        "           [--touch GESTURE] [--touch-before GESTURE] [--eased]   (down X Y; move X Y N; hold N; up; wait N)\n"
        "           [--cycles K] [--scroll PX] [--fb FILE] [--png FILE] [--tree] [--bands]\n"
        "           [--swap-to value|grid|list] [--swap-n N]\n"
        "           [--doc FILE] [--state-file FILE] [--state2-file FILE]\n"
        "           [--scroll-id ID] [--hoist]\n"
        "           [--dump-doc FILE]\n");
}

static const char *const SCREEN_NAMES[] = {
    [SCREEN_VALUE] = "value", [SCREEN_GRID] = "grid", [SCREEN_LIST] = "list", [SCREEN_SCALE41] = "scale41",
    [SCREEN_KNURL121] = "knurl121", [SCREEN_ARC] = "arc", [SCREEN_BAR] = "bar", [SCREEN_SLIDER] = "slider",
    [SCREEN_BUTTONS] = "buttons", [SCREEN_PAGE] = "page", [SCREEN_PAGE_SNAP] = "page-snap", [SCREEN_MIXED] = "mixed",
    [SCREEN_LIST_TEXT] = "list-text", [SCREEN_LIST_RICH] = "list-rich", [SCREEN_TABLE_TEXT] = "table-text",
};

static cmp_screen_t screen_of(const char *name)
{
    for (size_t screen = 0; screen < sizeof SCREEN_NAMES / sizeof SCREEN_NAMES[0]; screen++)
        if (SCREEN_NAMES[screen] && !strcmp(name, SCREEN_NAMES[screen])) return (cmp_screen_t) screen;
    fprintf(stderr, "no screen '%s'\n", name);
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

/* One frame of a scroll on a full-screen opaque overlay (the arms' sheet), with
 * the caller's screen underneath drawn or hidden. @req UI-22
 *
 * Nothing settles between the scroll and bench_overlay_draw():
 * lv_timer_handler() would draw the frame outside the region. */
static void run_sheet(int scroll_px, int cover)
{
    arm_sheet_open();
    settle(2000);
    pool("sheet");
    heap("sheet");
    bench_draw();
    if (cover) arm_sheet_cover();
    arm_sheet_scroll(scroll_px);
    bench_overlay_draw();
    pool("scrolled");
    heap("scrolled");
}

static void run_idle(int frames)
{
    bench_idle(frames);
    pool("idled");
    heap("idled");
}

static void run_update(int iterations)
{
    for (int step = 0; step < iterations; step++) bench_update(step + 1);
    region_settled("update");
    settle(2000);
    pool("updated");
    heap("updated");
    bench_draw();
}

static void run_redraw(int frames)
{
    for (int frame = 0; frame < frames; frame++) bench_redraw();
    pool("redrawn");
    heap("redrawn");
}

static void run_change(void)
{
    bench_change(1);
    pool("changed");
    heap("changed");
}

static void run_sweep(int frames)
{
    bench_sweep(frames);
    pool("swept");
    heap("swept");
}

/* A gesture through the pointer: the lead-in outside the region (a finger already down), then the measured one. */
static void run_touch(void)
{
    touch_play(&s_touch_before);
    bench_touch();
    printf("@@TOUCH {\"frames\":%d,\"settle_frames\":%d,\"flushes\":%d}\n", s_touch.count, s_touch_tail, s_touch_flushes);
    pool("touched");
    heap("touched");
}

/* A steady drag on a long list put at `at_px` first (outside every region): the lead-in gesture puts the finger down and past
 * the scroll slop, then each frame of the measured one is its own region, followed by where the list is. @req CAP-3 */
static void run_fling(int at_px)
{
    widgets_scroll_to(at_px);
    settle(esp_timer_get_time() / 1000 + 200);
    touch_play(&s_touch_before);
    for (int frame = 0; frame < s_touch.count; frame++) {
        int flushes = s_flushes, first = 0;
        touch_pointer_set(s_touch.frames[frame].x, s_touch.frames[frame].y, s_touch.frames[frame].down);
        bench_fling_frame();
        int offset = widgets_scroll_offset(&first);
        printf("@@FRAME {\"frame\":%d,\"offset\":%d,\"first\":%d,\"flushes\":%d}\n", frame, offset, first, s_flushes - flushes);
    }
    pool("flung");
    heap("flung");
}

static void run_steps(int count)
{
    for (int step = 1; step <= count; step++) {
        int flushes = s_flushes;
        bench_step(step);
        printf("@@FRAME {\"frame\":%d,\"flushes\":%d}\n", step - 1, s_flushes - flushes);
    }
}

static void run_swap(const char *target, int count)
{
    /* The peak is reset immediately before, so what comes back is the
     * high-water of the swap alone - which for a renderer that parses
     * the incoming document before releasing the outgoing one is
     * strictly higher than either screen's resting cost. */
    cmp_heap_mark();
    bench_swap(screen_of(target), count);
    settle(2000);
    pool("swapped");
    heap("swapped");
    bench_draw();
}

static void run_scroll(int iterations, int pixels)
{
    for (int step = 0; step < iterations; step++) bench_scroll(pixels);
    region_settled("scroll");
    settle(2000);
    pool("scrolled");
    heap("scrolled");
    bench_draw();
}

/* ------------------------------------------------------------- options --- */

enum option_kind { OPTION_TEXT, OPTION_NUMBER, OPTION_FLAG, OPTION_SIZE };

struct options {
    const char *screen_name, *framebuffer_path, *png_path, *operation;
    const char *swap_screen, *dump_path, *touch_spec, *touch_before_spec;
    const char *files[4];       /* --doc, --state-file, --state2-file, --scroll-id */
    int item_count, width, height, iterations, cycles, scroll_pixels;
    int swap_count, tree, hoist, eased, bands;
};

struct option_rule {
    const char *name;
    enum option_kind kind;
    size_t offset;              /* of the field in struct options; OPTION_SIZE fills width and height instead */
};

/* set_option() writes through the offset: a rule's kind must match its field's type. */
static const struct option_rule OPTION_RULES[] = {
    { "--screen",     OPTION_TEXT,   offsetof(struct options, screen_name) },
    { "--n",          OPTION_NUMBER, offsetof(struct options, item_count) },
    { "--op",         OPTION_TEXT,   offsetof(struct options, operation) },
    { "--iters",      OPTION_NUMBER, offsetof(struct options, iterations) },
    { "--cycles",     OPTION_NUMBER, offsetof(struct options, cycles) },
    { "--scroll",     OPTION_NUMBER, offsetof(struct options, scroll_pixels) },
    { "--fb",         OPTION_TEXT,   offsetof(struct options, framebuffer_path) },
    { "--png",        OPTION_TEXT,   offsetof(struct options, png_path) },
    { "--tree",       OPTION_FLAG,   offsetof(struct options, tree) },
    { "--swap-to",    OPTION_TEXT,   offsetof(struct options, swap_screen) },
    { "--swap-n",     OPTION_NUMBER, offsetof(struct options, swap_count) },
    { "--doc",           OPTION_TEXT, offsetof(struct options, files) },
    { "--state-file",    OPTION_TEXT, offsetof(struct options, files) + 1 * sizeof(char *) },
    { "--state2-file",   OPTION_TEXT, offsetof(struct options, files) + 2 * sizeof(char *) },
    { "--scroll-id",     OPTION_TEXT, offsetof(struct options, files) + 3 * sizeof(char *) },
    { "--size",       OPTION_SIZE,   0 },
    { "--hoist",      OPTION_FLAG,   offsetof(struct options, hoist) },
    { "--eased",      OPTION_FLAG,   offsetof(struct options, eased) },
    { "--bands",      OPTION_FLAG,   offsetof(struct options, bands) },
    { "--dump-doc",   OPTION_TEXT,   offsetof(struct options, dump_path) },
    { "--touch",      OPTION_TEXT,   offsetof(struct options, touch_spec) },
    { "--touch-before", OPTION_TEXT, offsetof(struct options, touch_before_spec) },
};

static const struct option_rule *find_option(const char *name)
{
    for (size_t slot = 0; slot < sizeof(OPTION_RULES) / sizeof(OPTION_RULES[0]); slot++) {
        if (!strcmp(name, OPTION_RULES[slot].name)) return &OPTION_RULES[slot];
    }
    return NULL;
}

/* False for a --size that is not WxH. */
static bool set_option(struct options *options, const struct option_rule *rule, const char *value)
{
    char *field = (char *) options + rule->offset;
    switch (rule->kind) {
    case OPTION_TEXT:   *(const char **) field = value; break;
    case OPTION_NUMBER: *(int *) field = atoi(value); break;
    case OPTION_FLAG:   *(int *) field = 1; break;
    case OPTION_SIZE:   return sscanf(value, "%dx%d", &options->width, &options->height) == 2;
    }
    return true;
}

/* False for an unknown option, one missing its value, or a --size that is not WxH. */
static bool parse_options(int argc, char **argv, struct options *options)
{
    for (int argument = 1; argument < argc; argument++) {
        const struct option_rule *rule = find_option(argv[argument]);
        const char *value = argument + 1 < argc ? argv[argument + 1] : NULL;
        if (!rule || (rule->kind != OPTION_FLAG && !value)) return false;
        if (!set_option(options, rule, value)) return false;
        if (rule->kind != OPTION_FLAG) argument++;
    }
    return true;
}

/* ------------------------------------------------------------ the run --- */

static void apply_files(const char *files[4])
{
    if (files[0] || files[1]) arm_set_files(files[0], files[1]);
    if (files[2]) arm_set_state2(files[2]);
    if (files[3]) arm_set_scroll_id(files[3]);
}

/* Written after arm_prepare() and before anything is built, so what lands on
 * disk is exactly the bytes this run renders. */
static void dump_document(const char *path)
{
    if (!path) return;
    const char *document = arm_document();
    FILE *file = document ? fopen(path, "w") : NULL;
    if (file) { fputs(document, file); fclose(file); }
}

static void run_follow_up(const struct options *options)
{
    const char *operation = options->operation;
    if (!strcmp(operation, "update")) run_update(options->iterations);
    else if (!strcmp(operation, "redraw")) run_redraw(options->iterations);
    else if (!strcmp(operation, "idle")) run_idle(options->iterations);
    else if (!strcmp(operation, "change")) run_change();
    else if (!strcmp(operation, "sweep")) run_sweep(options->iterations);
    else if (!strcmp(operation, "touch")) run_touch();
    else if (!strcmp(operation, "fling")) run_fling(options->scroll_pixels);
    else if (!strcmp(operation, "steps")) run_steps(options->iterations);
    else if (!strcmp(operation, "swap")) run_swap(options->swap_screen, options->swap_count);
    else if (!strcmp(operation, "scroll")) run_scroll(options->iterations, options->scroll_pixels);
    else if (!strncmp(operation, "sheet", 5)) run_sheet(options->scroll_pixels, !strcmp(operation, "sheet-covered"));
}

static void run_operation(const struct options *options, cmp_screen_t screen)
{
    if (!strcmp(options->operation, "cycle")) {
        run_cycle(options->cycles);
        return;
    }
    if (!strcmp(options->operation, "ladder")) {
        run_ladder(screen, options->item_count);
        return;
    }
    bench_build();
    /* Before settle(), and that ordering is the whole point: settle()
     * runs lv_timer_handler(), which would do any owed layout and erase
     * the evidence. */
    region_settled("build");
    if (!strcmp(options->operation, "draw")) bench_first_draw();
    settle(1000);
    pool("built");
    heap("built");
    bench_draw();
    pool("drawn");
    run_follow_up(options);
    printf("@@NODES {\"nodes\":%d}\n", arm_nodes());
}

/* The exit code: 4 when a requested file cannot be written. */
static int write_outputs(const char *framebuffer_path, const char *png_path)
{
    if (framebuffer_path) {
        const size_t pixels = (size_t) s_w * (size_t) s_h;
        FILE *file = fopen(framebuffer_path, "wb");
        if (!file) { fprintf(stderr, "cannot write %s\n", framebuffer_path); return 4; }
        fwrite(s_rgb, 3, pixels, file);
        fclose(file);
        printf("@@FB {\"path\":\"%s\",\"bytes\":%zu}\n", framebuffer_path, pixels * 3);
    }
    if (png_path && !png_write_rgb(png_path, s_rgb, s_w, s_h)) {
        fprintf(stderr, "cannot write %s\n", png_path);
        return 4;
    }
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    struct options options = {
        .screen_name = "value", .operation = "build", .swap_screen = "grid",
        .item_count = 12, .width = 480, .height = 320, .iterations = 1,
        .cycles = 10, .scroll_pixels = 40, .swap_count = 24,
    };
    if (!parse_options(argc, argv, &options)) { usage(); return 2; }
    cmp_screen_t screen = screen_of(options.screen_name);
    s_eased = options.eased;
    bool parsed = touch_parse(options.touch_before_spec, &s_touch_before);
    if (s_touch_before.count) s_touch_seed = s_touch_before.frames[s_touch_before.count - 1];
    if (!parsed || !touch_parse(options.touch_spec, &s_touch)) {
        fprintf(stderr, "lvglcmp: a --touch gesture that is none, or longer than %d frames\n", TOUCH_FRAMES_MAX);
        return 2;
    }

    heap("pre_lv");
    lv_init();
    lv_tick_set_cb(tick_cb);
    display_open(options.width, options.height, options.bands != 0);
    host_clock_set_us(0);
    pool("boot");
    heap("boot");

    /* The fixed cost, on its own. A hand-written screen sets up its styles
     * once and a renderer initialises its fonts and theme once; both are paid
     * before any screen exists and neither is a per-screen cost, so they are
     * measured here rather than inside the first build. */
    arm_init();
    if (!strcmp(options.operation, "touch") || !strcmp(options.operation, "fling")) arm_touch_open();
    pool("init");
    heap("init");

    arm_set_hoist(options.hoist != 0);
    arm_set_sheet(!strncmp(options.operation, "sheet", 5));
    apply_files(options.files);
    arm_prepare(screen, options.item_count);
    heap("prepared");
    /* From here the peak is this run's operations, not the fixture's. */
    cmp_heap_mark();
    dump_document(options.dump_path);

    printf("@@ARM {\"arm\":\"%s\",\"screen\":\"%s\",\"n\":%d,\"w\":%d,\"h\":%d,"
           "\"op\":\"%s\",\"iters\":%d}\n", arm_name(), options.screen_name, options.item_count,
           options.width, options.height, options.operation, options.iterations);

    run_operation(&options, screen);

    pool("end");
    heap("end");
    if (options.tree) cmp_dump_tree();
    return write_outputs(options.framebuffer_path, options.png_path);
}
