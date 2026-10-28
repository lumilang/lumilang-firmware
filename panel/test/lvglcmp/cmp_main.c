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
 * and run.py carry the link-time and run-time halves of this refusal. */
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
#include "fb_format.h"

void cmp_dump_tree(void);
uint64_t cmp_tree_geometry(void);

/* ------------------------------------------------------------- display */

static uint8_t *s_rgb;                 /* the "panel": w*h*3, top row first */
static int s_w, s_h;
static lv_display_t *s_disp;
static void *s_buf;

/* host_render.c's conversion (fb_format.h): this harness's frame and the tier-2 renderer's are the same picture. */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    fb_flush(LV_COLOR_FORMAT_NATIVE, area, px, s_rgb, s_w, 3);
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

/* The first frame of a built screen, and a frame of it drawn again whole: the two ops (`draw`, `redraw`) that price what
 * LVGL's draw of a widget costs, one name each for the reason below. @req UI-124 */
__attribute__((noinline, noipa)) static void bench_first_draw(void)
{
    lv_refr_now(s_disp);
}

__attribute__((noinline, noipa)) static void bench_redraw(void)
{
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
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
    lv_refr_now(s_disp);
}

/* ------------------------------------------------------ the sheet shape ---
 *
 * @req UI-22
 *
 * The settings sheet reduced to what decides a frame's cost: full-screen,
 * opaque, on **lv_layer_top()**, scrollable with more content than fits. It
 * lives here, not in an arm, because the question is LVGL's: the screen
 * underneath is drawn for every invalid area however opaque the overlay
 * (v9.4.0, `src/core/lv_refr.c`), so the two scenarios using it differ in one
 * flag and their instruction counts by that second render. */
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
        "usage: cmp --screen value|grid|list|scale41|knurl121 [--n N] [--size WxH]\n"
        "           [--op build|draw|redraw|update|scroll|idle|swap|cycle|ladder|sheet|\n"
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
    if (!strcmp(s, "scale41"))   return SCREEN_SCALE41;
    if (!strcmp(s, "knurl121"))  return SCREEN_KNURL121;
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

/* One frame of a scroll on a full-screen opaque overlay (sheet_build()), with
 * the caller's screen underneath drawn or hidden. @req UI-22
 *
 * Nothing settles between the scroll and bench_overlay_draw():
 * lv_timer_handler() would draw the frame outside the region.
 *
 * `cover` hides THE SCREEN'S CHILDREN, not the screen, as ui_settings.c does
 * (v9.4.0 dereferences NULL on a parentless remove_flag, fixed in v9.6.0,
 * lvgl/lvgl#10104); hiding the screen would measure a saving not adopted. */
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
    const char *swap_screen, *dump_path;
    const char *files[4];       /* --doc, --state-file, --state2-file, --scroll-id */
    int item_count, width, height, iterations, cycles, scroll_pixels;
    int swap_count, tree, hoist;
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
    { "--dump-doc",   OPTION_TEXT,   offsetof(struct options, dump_path) },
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

    heap("pre_lv");
    lv_init();
    lv_tick_set_cb(tick_cb);
    display_open(options.width, options.height);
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

    arm_set_hoist(options.hoist != 0);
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
