/* tools/lumilangcompare.py's QEMU esp32c3 and esp32s3 bench, linked only through PANEL_DEBUG_MODULES and
 * wrapping app_main (wrap/): a debug image, never a release one. One boot measures every variant of a bundle that
 * the driver wrote into raw flash at BUNDLE_OFFSET: each starts from the same empty document, so pool and heap
 * are the variant's own, then opens, draws, idles, redraws a box and puts the events (state patches, taps, drags) through, each counted in retired
 * instructions (minstret, or the xtensa ICOUNT) with the refreshes and pixels it flushed. @req MEA-3 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "spi_flash_mmap.h"
#include "lvgl.h"
#include "src/display/lv_display_private.h"
#include "lumilang.h"
#include "lumilang_theme.h"
#include "lumilang_icons.h"
#include "images/icons_compiled.h"
#include "../bench_support.h"

#if CONFIG_IDF_TARGET_ARCH_RISCV
#define BUNDLE_OFFSET 0x250000u   /* past the QEMU table's `storage` (panel/partitions.qemu.csv); lumilangcompare.py TARGETS */
#else
#define BUNDLE_OFFSET 0x800000u   /* past panel/partitions.csv's `storage`, in the esp32s3's 16 MB */
#endif
#define FRAME_MS 33   /* LV_DEF_REFR_PERIOD: the panel refreshes on this timer */
#define OUT(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)

void compare_bench_register(void) {}   /* kept by the -u panel/main/CMakeLists.txt adds for each debug module */

static size_t heap_used(void) { return heap_caps_get_total_size(MALLOC_CAP_DEFAULT) - heap_caps_get_free_size(MALLOC_CAP_DEFAULT); }

/* ---- the bundle: NUL-terminated strings, see tools/lumilangcompare.py bundle() ---- */
static const char *s_cursor;
static const char *next_field(void)
{
    const char *field = s_cursor;
    s_cursor += strlen(field) + 1;
    return field;
}

/* ---- display and clock ---- */
static uint32_t s_ms = 1000;
static uint32_t tick_source(void) { return s_ms; }
static int s_width = 480, s_height = 480, s_warm = 1;
static lv_display_t *s_display;
static uint64_t s_flushed_px;
static uint32_t s_flushes;

static void flush_band(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void) pixels;
    s_flushed_px += (uint64_t) lv_area_get_size(area);
    s_flushes++;
    lv_display_flush_ready(display);
}

static size_t pool_used(void)
{
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    return monitor.total_size - monitor.free_size;
}

static int count_objects(lv_obj_t *object)
{
    int total = 1;
    for (uint32_t index = 0; index < lv_obj_get_child_count(object); index++)
        total += count_objects(lv_obj_get_child(object, (int32_t) index));
    return total;
}

/* The finger an event's touch moves, read by LVGL's pointer each timer pass. */
static int32_t s_touch_x, s_touch_y;
static bool s_touch_down;

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    data->point.x = s_touch_x;
    data->point.y = s_touch_y;
    data->state = s_touch_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    lumilang_input(s_touch_x, s_touch_y, s_touch_down, lv_tick_get());
}

static bool settled(void) { return !lv_anim_count_running() && !s_display->inv_p; }

static void frame_step(void)
{
    s_ms += FRAME_MS;
    lv_timer_handler();
}

static void idle_until_settled(void)
{
    for (int frame = 0; frame < 200 && !settled(); frame++) frame_step();
}

/* ---- measured regions, one name each so a profile can tell them apart ---- */
static const char *s_doc, *s_state;
static lumilang_report_t s_report;
static esp_err_t s_error;
static lv_area_t s_box;

__attribute__((noinline, noipa)) static void bench_build(void)
{
    memset(&s_report, 0, sizeof s_report);
    s_error = lumilang_load(s_doc, s_state, &s_report);
}

__attribute__((noinline, noipa)) static void bench_first(void) { lumilang_refresh_now(); }

__attribute__((noinline, noipa)) static void bench_idle(void) { frame_step(); }

__attribute__((noinline, noipa)) static void bench_redraw(void)
{
    lv_obj_invalidate_area(lv_screen_active(), &s_box);
    lumilang_refresh_now();
}

enum { FRAMES_KEPT = 128, FRAMES_MAX = 200 };
static int s_refreshes, s_frames;
static uint32_t s_per_frame[FRAMES_KEPT];

static void counted_frame(uint32_t *frame_start)
{
    uint32_t flushes = s_flushes;
    frame_step();
    if (s_flushes != flushes) s_refreshes++;
    if (s_frames < FRAMES_KEPT) s_per_frame[s_frames] = counter() - *frame_start;
    *frame_start = counter();
    s_frames++;
}

/* A touch, as host_inval.inc's script steps move it: `tap X Y` is two frames down and the lift, `drag X0 Y0 X1 Y1 N`
 * one frame down at the start, N frames moving to the end, the lift (a still finger is a press held N frames). */
static void touch_event(const char *touch, uint32_t *frame_start)
{
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, steps = 0;
    if (sscanf(touch, "tap %d %d", &x0, &y0) == 2) {
        s_touch_x = x0, s_touch_y = y0, s_touch_down = true;
        counted_frame(frame_start);
        counted_frame(frame_start);
    } else if (sscanf(touch, "drag %d %d %d %d %d", &x0, &y0, &x1, &y1, &steps) == 5 && steps > 0) {
        s_touch_x = x0, s_touch_y = y0, s_touch_down = true;
        counted_frame(frame_start);
        for (int step = 1; step <= steps; step++) {
            s_touch_x = x0 + (x1 - x0) * step / steps;
            s_touch_y = y0 + (y1 - y0) * step / steps;
            counted_frame(frame_start);
        }
    }
    s_touch_down = false;
}

/* The patch or the touch, then one timer pass every 33 ms until nothing animates and nothing is owed. */
__attribute__((noinline, noipa)) static void bench_event(const char *state)
{
    lumilang_report_t report;
    memset(&report, 0, sizeof report);
    s_refreshes = s_frames = 0;
    uint32_t frame_start = counter();
    if (!strncmp(state, "@T ", 3)) touch_event(state + 3, &frame_start);
    else lumilang_patch(state, &report);
    do counted_frame(&frame_start);
    while (!settled() && s_frames < FRAMES_MAX);
}

static void run_event(const char *variant, const char *label, const char *state)
{
    s_flushed_px = 0;
    const uint32_t flushes_before = s_flushes;
    uint32_t start = counter();
    bench_event(state);
    uint32_t total = counter() - start;
    OUT("@@FCMP EVENT {\"variant\":\"%s\",\"event\":\"%s\",\"instr\":%lu,\"refreshes\":%d,\"frames\":%d,\"flushed_px\":%llu,\"flushes\":%u,"
        "\"per_frame\":[",
        variant, label, (unsigned long) total, s_refreshes, s_frames, (unsigned long long) s_flushed_px, (unsigned) (s_flushes - flushes_before));
    for (int frame = 0; frame < s_frames && frame < FRAMES_KEPT; frame++) printf("%s%lu", frame ? "," : "", (unsigned long) s_per_frame[frame]);
    OUT("]}\n");
}

/* ---- set-up, as the panel's own boot leaves it (panel_display.c, main.c) ---- */
static void lumilang_setup(bool round)
{
    lumilang_theme_init();
    lumilang_icons_set(&icons_compiled);
    lumilang_set_dpi(150);
    lumilang_set_scale(1.0f);
    lumilang_set_seed(1);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
    lumilang_set_shape(round ? "round" : "rect");
}

static bool display_setup(int band_lines)
{
    lv_init();
    lv_tick_set_cb(tick_source);
    s_display = lv_display_create(s_width, s_height);
    size_t band_bytes = (size_t) s_width * (size_t) band_lines * 2;
    void *band = heap_caps_malloc(band_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!band) {
        OUT("@@FCMP FATAL {\"why\":\"no internal RAM for a %u B band\"}\n", (unsigned) band_bytes);
        return false;
    }
    lv_display_set_buffers(s_display, band, NULL, (uint32_t) band_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_display, flush_band);
    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, touch_read);
    idle_until_settled();
    return true;
}

static const char EMPTY_DOC[] = "{\"lumilang\":1,\"id\":\"lumilangcompare\",\"root\":{\"type\":\"box\",\"width\":\"fill\",\"height\":\"fill\"}}";

static void run_variant(void)
{
    const char *name = next_field();
    s_doc = next_field();
    s_state = next_field();
    int events = atoi(next_field());

    lumilang_report_t report;
    /* what a document leaves behind for good (caches, tables, the allocator's splits) is left before the count, so the
     * order of the variants does not matter: two passes of load, draw and settle, then the empty document */
    for (int pass = 0; pass < 2 * s_warm; pass++) {
        lumilang_load(s_doc, s_state, &report);
        lumilang_refresh_now();
        idle_until_settled();
        lumilang_load(EMPTY_DOC, "{}", &report);
        lumilang_refresh_now();
        idle_until_settled();
    }
    /* every variant starts from the same empty document, so what it holds is its own document less that one */
    lumilang_load(EMPTY_DOC, "{}", &report);
    lumilang_refresh_now();
    idle_until_settled();
    size_t pool0 = pool_used(), heap0 = heap_used();
    int objects0 = count_objects(lv_screen_active());

    uint32_t start = counter();
    bench_build();
    uint32_t build = counter() - start;
    size_t pool_built = pool_used(), heap_built = heap_used();
    s_flushed_px = 0;
    start = counter();
    bench_first();
    uint32_t first = counter() - start;
    uint64_t first_px = s_flushed_px;
    idle_until_settled();
    OUT("@@FCMP OPEN {\"variant\":\"%s\",\"err\":%d,\"nodes\":%d,\"ignored\":%d,\"doc_bytes\":%u,\"build\":%lu,\"first\":%lu,"
        "\"first_px\":%llu,\"pool_built\":%ld,\"heap_built\":%ld,\"pool\":%ld,\"heap\":%ld,\"objects\":%d,\"int_free\":%u,"
        "\"int_largest\":%u}\n",
        name, (int) s_error, s_report.nodes, s_report.ignored_props, (unsigned) strlen(s_doc), (unsigned long) build,
        (unsigned long) first, (unsigned long long) first_px, (long) (pool_built - pool0), (long) (heap_built - heap0),
        (long) (pool_used() - pool0), (long) (heap_used() - heap0), count_objects(lv_screen_active()) - objects0,
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (s_error != ESP_OK) {   /* a refusal is a result: the events cannot run on a screen that never opened */
        for (int event = 0; event < events; event++) {
            next_field();
            next_field();
        }
        return;
    }

    uint64_t idle_total = 0;
    const int idles = 5;
    s_flushed_px = 0;
    for (int iteration = 0; iteration < idles; iteration++) {
        start = counter();
        bench_idle();
        idle_total += counter() - start;
    }
    uint64_t redraw_total = 0, redraw_px = 0;
    const int redraws = 3;
    for (int iteration = 0; iteration < redraws; iteration++) {
        s_flushed_px = 0;
        start = counter();
        bench_redraw();
        redraw_total += counter() - start;
        redraw_px = s_flushed_px;
        s_ms += FRAME_MS;
    }
    OUT("@@FCMP STEADY {\"variant\":\"%s\",\"idle\":%llu,\"redraw\":%llu,\"redraw_px\":%llu}\n", name,
        (unsigned long long) (idle_total / idles), (unsigned long long) (redraw_total / redraws), (unsigned long long) redraw_px);
    for (int event = 0; event < events; event++) {
        const char *label = next_field();
        run_event(name, label, next_field());
    }
    OUT("@@FCMP AFTER {\"variant\":\"%s\",\"pool\":%ld,\"heap\":%ld}\n", name, (long) (pool_used() - pool0), (long) (heap_used() - heap0));
}

static void bench(const char *bundle)
{
    s_cursor = bundle;
    if (strcmp(next_field(), "FCMP1")) {
        OUT("@@FCMP FATAL {\"why\":\"no bundle at flash offset 0x%x\"}\n", (unsigned) BUNDLE_OFFSET);
        return;
    }
    int round = 0, band_lines = 51;
    sscanf(next_field(), "w=%d h=%d round=%d band=%d warm=%d", &s_width, &s_height, &round, &band_lines, &s_warm);
    int variants = atoi(next_field());
    const char *box = next_field();
    s_box = (lv_area_t) { 0, 0, s_width - 1, s_height - 1 };
    int box_x, box_y, box_width, box_height;
    if (sscanf(box, "%d,%d,%d,%d", &box_x, &box_y, &box_width, &box_height) == 4)
        s_box = (lv_area_t) { box_x, box_y, box_x + box_width - 1, box_y + box_height - 1 };
    lumilang_setup(round);
    if (!display_setup(band_lines)) return;
    OUT("@@FCMP BAND {\"w\":%d,\"h\":%d,\"round\":%d,\"lines\":%d,\"int_free\":%u,\"target\":\"%s\"}\n", s_width, s_height, round,
        band_lines, (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL), CONFIG_IDF_TARGET);
    for (int variant = 0; variant < variants; variant++) run_variant();
    OUT("@@FCMP DONE {\"variants\":%d,\"stack_free\":%u}\n", variants, (unsigned) uxTaskGetStackHighWaterMark(NULL));
}

static void bench_task(void *parameter)
{
    (void) parameter;
    const char *bundle = bundle_map(BUNDLE_OFFSET, "FCMP");
    counter_start();
    bench(bundle);
    fflush(stdout);
    esp_restart();   /* QEMU runs with -no-reboot, so a finished bench ends the emulator: the driver needs no signal */
}

BENCH_BOOT(bench_task, "lumilangcompare", 16384)
