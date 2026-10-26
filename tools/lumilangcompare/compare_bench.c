/* tools/lumilangcompare.py's QEMU esp32c3 and esp32s3 bench, linked only through PANEL_DEBUG_MODULES and
 * wrapping app_main (wrap/): a debug image, never a release one. One boot measures every variant of a bundle that
 * the driver wrote into raw flash at BUNDLE_OFFSET: each starts from the same empty document, so pool and heap
 * are the variant's own, then opens, draws, idles, redraws a box and puts the events through, each counted in retired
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

#if CONFIG_IDF_TARGET_ARCH_RISCV
#define BUNDLE_OFFSET 0x250000u   /* past the QEMU table's `storage` (panel/partitions.qemu.csv); lumilangcompare.py TARGETS */
#else
#define BUNDLE_OFFSET 0x800000u   /* past panel/partitions.csv's `storage`, in the esp32s3's 16 MB */
#endif
#define FRAME_MS 33   /* LV_DEF_REFR_PERIOD: the panel refreshes on this timer */
#define OUT(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)

void compare_bench_register(void) {}   /* kept by the -u panel/main/CMakeLists.txt adds for each debug module */

/* Instructions retired: `minstret` on riscv, and on xtensa the debug ICOUNT, which CCOUNT is not (it counts cycles of QEMU's
 * clock); started once, at level 15 so every instruction counts. */
static inline uint32_t counter(void)
{
    uint32_t value;
#if CONFIG_IDF_TARGET_ARCH_RISCV
    __asm__ volatile("csrr %0, minstret" : "=r"(value));
#else
    __asm__ volatile("rsr.icount %0" : "=a"(value));
#endif
    return value;
}

static void counter_start(void)
{
#if !CONFIG_IDF_TARGET_ARCH_RISCV
    __asm__ volatile("movi a2, 0\n wsr.icount a2\n movi a2, 15\n wsr.icountlevel a2\n isync" ::: "a2");
#endif
}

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

__attribute__((noinline, noipa)) static void bench_first(void) { lv_refr_now(s_display); }

__attribute__((noinline, noipa)) static void bench_idle(void) { frame_step(); }

__attribute__((noinline, noipa)) static void bench_redraw(void)
{
    lv_obj_invalidate_area(lv_screen_active(), &s_box);
    lv_refr_now(s_display);
}

enum { FRAMES_KEPT = 128, FRAMES_MAX = 200 };
static int s_refreshes, s_frames;
static uint32_t s_per_frame[FRAMES_KEPT];

/* The patch, then one timer pass every 33 ms until nothing animates and nothing is owed. */
__attribute__((noinline, noipa)) static void bench_event(const char *state)
{
    lumilang_report_t report;
    memset(&report, 0, sizeof report);
    s_refreshes = s_frames = 0;
    uint32_t frame_start = counter();
    lumilang_patch(state, &report);
    do {
        uint32_t flushes = s_flushes;
        frame_step();
        if (s_flushes != flushes) s_refreshes++;
        if (s_frames < FRAMES_KEPT) s_per_frame[s_frames] = counter() - frame_start;
        frame_start = counter();
        s_frames++;
    } while (!settled() && s_frames < FRAMES_MAX);
}

static void run_event(const char *variant, const char *label, const char *state)
{
    s_flushed_px = 0;
    uint32_t start = counter();
    bench_event(state);
    uint32_t total = counter() - start;
    OUT("@@FCMP EVENT {\"variant\":\"%s\",\"event\":\"%s\",\"instr\":%lu,\"refreshes\":%d,\"frames\":%d,\"flushed_px\":%llu,"
        "\"per_frame\":[",
        variant, label, (unsigned long) total, s_refreshes, s_frames, (unsigned long long) s_flushed_px);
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
        lv_refr_now(s_display);
        idle_until_settled();
        lumilang_load(EMPTY_DOC, "{}", &report);
        lv_refr_now(s_display);
        idle_until_settled();
    }
    /* every variant starts from the same empty document, so what it holds is its own document less that one */
    lumilang_load(EMPTY_DOC, "{}", &report);
    lv_refr_now(s_display);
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
    uint32_t length = 0;
    if (esp_flash_read(NULL, &length, BUNDLE_OFFSET, sizeof length) != ESP_OK || length == 0 || length > 0x180000u) {
        OUT("@@FCMP FATAL {\"why\":\"no bundle at flash offset 0x%x (length %lu)\"}\n@@FCMP DONE {}\n", (unsigned) BUNDLE_OFFSET,
            (unsigned long) length);
        esp_restart();
    }
    const void *mapped = NULL;
    spi_flash_mmap_handle_t handle;
    /* mapped, not copied: a document read into the heap would be heap the variant does not own */
    if (spi_flash_mmap(BUNDLE_OFFSET, (length + 4 + 0xffffu) & ~0xffffu, SPI_FLASH_MMAP_DATA, &mapped, &handle) != ESP_OK) {
        OUT("@@FCMP FATAL {\"why\":\"cannot map the bundle\"}\n@@FCMP DONE {}\n");
        esp_restart();
    }
    counter_start();
    bench((const char *) mapped + 4);
    fflush(stdout);
    esp_restart();   /* QEMU runs with -no-reboot, so a finished bench ends the emulator: the driver needs no signal */
}

void __wrap_app_main(void)
{
    xTaskCreatePinnedToCore(bench_task, "lumilangcompare", 16384, NULL, 5, NULL, 0);
}

/* QEMU's SAR never finishes a conversion, so esp_adc's boot-time self-calibration would spin forever: skipped. */
void __wrap_adc_calc_hw_calibration_code(int unit, int attenuation);
void __wrap_adc_calc_hw_calibration_code(int unit, int attenuation)
{
    (void) unit;
    (void) attenuation;
}
