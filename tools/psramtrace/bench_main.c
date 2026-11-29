/* esp32s3 bench for tools/psramtrace.py, linked only through PANEL_DEBUG_MODULES (wrap/ swaps app_main and the
 * allocator calls). One document a boot, read from ota_1 into PSRAM; open, repaints, idle, patches and drags, each
 * window between two psrt_mark() calls, each phase ended by psrt_phase(); ICOUNT per window as a cross-check.
 * `@@W n kind idx instructions flushes us flush_work pixels`: flush_work is the hash and shadow copy, left out of
 * instructions (not of us, nor of psramtrace's own count and fills between the marks). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "lvgl.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_icons.h"
#include "paint_meter.h"
#include "images/icons_compiled.h"

#define OUT(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)

volatile uint32_t psrt_sink;
void __attribute__((noinline, used)) psrt_mark(void) { psrt_sink += 1; __asm__ volatile("" ::: "memory"); }
void __attribute__((noinline, used)) psrt_phase(void) { psrt_sink += 2; __asm__ volatile("" ::: "memory"); }

/* ICOUNT counts only inside a window: past 2^32 - 1 it raises a debug exception the panic re-raises on every instruction.
 * The octal (glass) build leaves the debug counter alone and reads 0. */
static inline void counter_arm(uint32_t level)
{
#if CONFIG_SPIRAM_MODE_QUAD
    uint32_t zero = 0;
    __asm__ volatile("wsr.icount %0\n wsr.icountlevel %1\n isync" ::"a"(zero), "a"(level));
#else
    (void) level;
#endif
}

static inline uint32_t counter(void)
{
    uint32_t v;
    __asm__ volatile("rsr.icount %0" : "=a"(v));
    return v;
}

/* ---- the arm: where LumiLang's own memory (luminode_mem(): heap_caps_realloc with SPIRAM|8BIT) goes ---- */
/* 'A' as built (PSRAM), 'B' internal RAM, 'C' internal only for a block of at least s_c_min bytes */
static char s_arm = 'A';
static size_t s_c_min = 0, s_int_reserve = 16384;
#define FA_MAX 8192
typedef struct { void *p; uint32_t n; } fa_t;
static fa_t *s_fa;                     /* in PSRAM, only when tracking (track=1): it costs fills of its own */
static bool s_track;
static uint32_t s_fa_n, s_fa_lost, s_fa_int_refused;
static size_t s_fa_bytes, s_fa_int_bytes, s_fa_int_peak, s_fa_peak;

static fa_t *fa_find(void *p)
{
    for (uint32_t i = 0; i < s_fa_n; i++)
        if (s_fa[i].p == p) return &s_fa[i];
    return NULL;
}

static void fa_drop(void *p)
{
    fa_t *e = p && s_track ? fa_find(p) : NULL;
    if (!e) return;
    s_fa_bytes -= e->n;
    if (esp_ptr_internal(e->p)) s_fa_int_bytes -= e->n;
    *e = s_fa[--s_fa_n];
}

static void fa_add(void *p, size_t n)
{
    if (!s_track) return;
    if (s_fa_n == FA_MAX) {
        s_fa_lost++;
        return;
    }
    s_fa[s_fa_n++] = (fa_t) { p, (uint32_t) n };
    s_fa_bytes += n;
    if (s_fa_bytes > s_fa_peak) s_fa_peak = s_fa_bytes;
    if (esp_ptr_internal(p)) {
        s_fa_int_bytes += n;
        if (s_fa_int_bytes > s_fa_int_peak) s_fa_int_peak = s_fa_int_bytes;
    }
}

void *__real_heap_caps_realloc(void *p, size_t n, uint32_t caps);
void __real_free(void *p);

/* `p` (old bytes `old`) moved into a fresh block of `caps`, or NULL with `p` untouched: never a cross-heap realloc. */
static void *move_to(void *p, size_t old, size_t n, uint32_t caps)
{
    void *r = heap_caps_malloc(n, caps);
    if (r && p) {
        memcpy(r, p, old < n ? old : n);
        __real_free(p);
    }
    return r;
}

static void *place_inside(void *p, size_t old, size_t n)
{
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < n + s_int_reserve) return NULL;
    if (p && !esp_ptr_internal(p)) return move_to(p, old, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return __real_heap_caps_realloc(p, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void *__wrap_heap_caps_realloc(void *p, size_t n, uint32_t caps)
{
    if (caps != (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) return __real_heap_caps_realloc(p, n, caps);
    size_t old = p ? heap_caps_get_allocated_size(p) : 0;
    /* C: a block of cmin bytes or more goes inside and stays there when lumilang_trim() shrinks it */
    bool in = s_arm == 'B' || (s_arm == 'C' && (n >= s_c_min || (p && esp_ptr_internal(p))));
    void *r = in ? place_inside(p, old, n) : NULL;
    if (in && !r) s_fa_int_refused++;
    if (!r) r = p && esp_ptr_internal(p) ? move_to(p, old, n, caps) : __real_heap_caps_realloc(p, n, caps);
    if (r) {
        fa_drop(p);
        fa_add(r, n);
    }
    return r;
}

/* QEMU's SAR never finishes a conversion, so esp_adc's boot-time self-calibration would spin forever: skipped. */
void __wrap_adc_calc_hw_calibration_code(int unit, int atten);
void __wrap_adc_calc_hw_calibration_code(int unit, int atten)
{
    (void) unit;
    (void) atten;
}

void __wrap_free(void *p)
{
    if (s_track && p && s_fa_n) fa_drop(p);
    __real_free(p);
}

static void *s_pool;
void *__real_panel_lv_pool_alloc(size_t bytes);
void *__wrap_panel_lv_pool_alloc(size_t bytes)
{
    s_pool = __real_panel_lv_pool_alloc(bytes);
    OUT("@@PSRT {\"pool\":[%lu,%u]}\n", (unsigned long) (uintptr_t) s_pool, (unsigned) bytes);
    return s_pool;
}

/* LumiLang's live blocks, for the driver's page attribution */
static void fa_dump(const char *at)
{
    if (!s_track) return;
    OUT("@@PSRT {\"lumilang_mem\":\"%s\",\"blocks\":%lu,\"bytes\":%u,\"peak\":%u,\"int_bytes\":%u,\"int_peak\":%u,"
        "\"int_refused\":%lu,\"lost\":%lu}\n", at, (unsigned long) s_fa_n, (unsigned) s_fa_bytes, (unsigned) s_fa_peak,
        (unsigned) s_fa_int_bytes, (unsigned) s_fa_int_peak, (unsigned long) s_fa_int_refused,
        (unsigned long) s_fa_lost);
    for (uint32_t i = 0; i < s_fa_n; i += 16) {
        printf("@@FA");
        for (uint32_t k = i; k < s_fa_n && k < i + 16; k++)
            printf(" %lx:%lx", (unsigned long) (uintptr_t) s_fa[k].p, (unsigned long) s_fa[k].n);
        printf("\n");
    }
    fflush(stdout);
}

/* ---- bundle ---- */
static const char *s_cur;
static const char *next(void)
{
    const char *s = s_cur;
    s_cur += strlen(s) + 1;
    return s;
}

/* ---- display ---- */
static uint32_t s_ms, s_end, s_flushes, s_win;
static int32_t s_px, s_py;
static bool s_pressed;
static uint32_t tick_cb(void) { return s_ms; }

/* FNV-1a of every flushed byte, and of the frame those flushes assemble (a shadow of the glass), which a band height does not change. */
static uint32_t s_flush_hash = 2166136261u, s_bytes_flushed, s_flush_work, s_window_pixels;
static uint16_t *s_shadow;
static int s_shadow_width, s_shadow_height;
static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    const uint32_t entry = counter();   /* the hash and copy are the bench's, not the draw's: ICOUNT is wound back over them */
    const int width = a->x2 - a->x1 + 1, height = a->y2 - a->y1 + 1;
    const uint32_t stride = lv_draw_buf_width_to_stride((uint32_t) width, LV_COLOR_FORMAT_RGB565);
    for (int row = 0; row < height; row++) {
        const uint8_t *line = px + (size_t) row * stride;
        for (int offset = 0; offset < width * 2; offset++) s_flush_hash = (s_flush_hash ^ line[offset]) * 16777619u;
        if (s_shadow && a->y1 + row < s_shadow_height) memcpy(s_shadow + (size_t) (a->y1 + row) * s_shadow_width + a->x1, line, (size_t) width * 2);
    }
    s_bytes_flushed += (uint32_t) width * height * 2;
    s_window_pixels += (uint32_t) width * height;
    s_flush_work += counter() - entry;
    __asm__ volatile("wsr.icount %0\n isync" ::"a"(entry));
    s_flushes++;
    lv_display_flush_ready(d);
}


/* 33 ms of main.c's loop on a virtual clock */
static void frame_run(void)
{
    s_end += 33;
    lumilang_input(s_px, s_py, s_pressed, lv_tick_get());   /* the panel feeds LumiLang itself; LVGL links no indev */
    while ((int32_t) (s_ms - s_end) < 0) {
        uint32_t w = lv_timer_handler();
        s_ms += w == 0 ? 5 : w > 100 ? 100 : w;
    }
}

uint32_t paint_meter[PAINT_METER_SLOTS];
static int64_t s_t0;

static void win_open(void)
{
    memset(paint_meter, 0, sizeof paint_meter);
    s_flush_work = s_window_pixels = 0;
    psrt_mark();
    s_t0 = esp_timer_get_time();
    counter_arm(15);
}

static void win_close(const char *kind, int idx, uint32_t f0)
{
    uint32_t used = counter();
    counter_arm(0);
    int64_t us = esp_timer_get_time() - s_t0;   /* wall time on glass; virtual (icount) time under QEMU */
    psrt_mark();
    OUT("@@W %lu %s %d %lu %lu %lld %lu %lu\n", (unsigned long) s_win++, kind, idx, (unsigned long) used,
        (unsigned long) (s_flushes - f0), (long long) us, (unsigned long) s_flush_work, (unsigned long) s_window_pixels);
    if (s_flushes != f0) {
        uint32_t frame_hash = 2166136261u;
        if (s_shadow) for (size_t index = 0; index < (size_t) s_shadow_width * s_shadow_height; index++) frame_hash = (frame_hash ^ s_shadow[index]) * 16777619u;
        OUT("@@H %lu %s %d flush=%08lx frame=%08lx bytes=%lu\n", (unsigned long) (s_win - 1), kind, idx, (unsigned long) s_flush_hash, (unsigned long) frame_hash, (unsigned long) s_bytes_flushed);
    }
    OUT("@@M %lu %s %d", (unsigned long) (s_win - 1), kind, idx);
    for (int slot = 0; slot < PAINT_METER_SLOTS; slot++) OUT(" %lu", (unsigned long) paint_meter[slot]);
    OUT("\n");
    vTaskDelay(1);   /* outside the window: the idle task runs, as between a board's frames */
}

static void frame(const char *kind, int idx)
{
    uint32_t f0 = s_flushes;
    win_open();
    frame_run();
    win_close(kind, idx, f0);
}

static void phase(const char *name)
{
    OUT("@@PHASE %s\n", name);
    psrt_phase();
}

static lv_display_t *display_open(int width, int height, int band, int dpi)
{
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *display = lv_display_create(width, height);
    lv_display_set_flush_cb(display, flush_cb);
    size_t bytes = (size_t) width * band * 2;
    void *b1 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    void *b2 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!b1 || !b2) {
        OUT("@@PSRT {\"fatal\":\"no internal DMA RAM for two %u B bands\"}\n", (unsigned) bytes);
        return NULL;
    }
    lv_display_set_buffers(display, b1, b2, (uint32_t) bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    s_shadow_width = width;
    s_shadow_height = height;
    s_shadow = heap_caps_calloc((size_t) width * height, 2, MALLOC_CAP_SPIRAM);
    lumilang_icons_set(&icons_compiled);
    lumilang_set_dpi(dpi);
    lumilang_set_shape("rect");
    lumilang_refresh_now();
    vTaskDelay(2);
    return display;
}

static void bench(const char *bundle)
{
    s_cur = bundle;
    if (strcmp(next(), "PSRT1")) {
        OUT("@@PSRT {\"fatal\":\"no bundle in ota_1\"}\n");
        return;
    }
    const char *name = next(), *params = next();
    const char *doc_src = next(), *st0 = next();
    int w = 480, h = 320, dpi = 150, band = 51, idle = 60, stat = 5, settle = 10, c_min = 0, reserve = 16384, track = 0;
    char arm = 'A';
    sscanf(params, "w=%d h=%d dpi=%d band=%d idle=%d static=%d settle=%d arm=%c cmin=%d reserve=%d track=%d", &w, &h,
           &dpi, &band, &idle, &stat, &settle, &arm, &c_min, &reserve, &track);
    s_arm = arm;
    s_c_min = (size_t) c_min;
    s_int_reserve = (size_t) reserve;
    s_track = track && (s_fa = heap_caps_calloc(FA_MAX, sizeof *s_fa, MALLOC_CAP_SPIRAM)) != NULL;
    size_t dl = strlen(doc_src);
    char *doc = heap_caps_malloc(dl + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    memcpy(doc, doc_src, dl + 1);
    OUT("@@PSRT {\"pair\":\"%s\",\"params\":\"%s\",\"doc_bytes\":%u,\"psram_total\":%u,\"int_free\":%u,"
        "\"int_largest\":%u}\n", name, params, (unsigned) dl, (unsigned) heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    lv_display_t *display = display_open(w, h, band, dpi);
    if (!display) return;
    OUT("@@PSRT {\"int_free_display\":%u}\n", (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    phase("boot");

    lumilang_report_t rep = { 0 };
    uint32_t f0 = s_flushes;
    win_open();
    esp_err_t err = lumilang_load(doc, st0, &rep);
    win_close("build", 0, f0);
    f0 = s_flushes;
    win_open();
    lumilang_refresh_now();
    win_close("draw", 0, f0);
    OUT("@@PSRT {\"open\":\"%s\",\"nodes\":%d,\"int_free\":%u,\"int_min\":%u}\n", esp_err_to_name(err), rep.nodes,
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    fa_dump("open");
    phase("open");
    if (err != ESP_OK) {
        OUT("@@PSRT done refused\n");
        return;
    }
    for (int i = 0; i < stat; i++) {
        f0 = s_flushes;
        win_open();
        lumilang_redraw();
        lumilang_refresh_now();
        win_close("repaint", i, f0);
    }
    phase("repaint");
    s_end = s_ms;
    for (int i = 0; i < idle; i++) frame("idle", i);
    phase("idle");
    int np = atoi(next());
    for (int i = 0; i < np; i++) {
        const char *st = next();
        f0 = s_flushes;
        win_open();
        esp_err_t e = lumilang_patch(st, &rep);
        frame_run();
        win_close(e == ESP_OK ? "patch" : "patch_err", i, f0);
        for (int k = 0; k < settle; k++) frame("settle", i);
    }
    phase("patch");
    int nd = atoi(next());
    for (int i = 0; i < nd; i++) {
        int x0, y0, x1, y1, steps;
        if (sscanf(next(), "%d %d %d %d %d", &x0, &y0, &x1, &y1, &steps) != 5 || steps < 1) continue;
        s_px = x0;
        s_py = y0;
        s_pressed = true;
        frame("press", i);
        for (int k = 1; k <= steps; k++) {
            s_px = x0 + (x1 - x0) * k / steps;
            s_py = y0 + (y1 - y0) * k / steps;
            frame("drag", i);
        }
        s_pressed = false;
        frame("release", i);
        for (int k = 0; k < settle; k++) frame("settle", i);
    }
    phase("drag");
    fa_dump("end");
    OUT("@@PSRT {\"end\":1,\"int_free\":%u,\"int_min\":%u}\n@@PSRT done ok\n",
        (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static void bench_task(void *arg)
{
    (void) arg;
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
        OUT("@@PSRT {\"fatal\":\"no PSRAM came up\"}\n@@PSRT done refused\n");
        vTaskDelete(NULL);
    }
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    uint32_t len = 0;
    if (!p || esp_partition_read(p, 0, &len, 4) != ESP_OK || len == 0 || len > p->size - 4) {
        OUT("@@PSRT {\"fatal\":\"no bundle (len %lu)\"}\n@@PSRT done refused\n", (unsigned long) len);
        vTaskDelete(NULL);
    }
    char *b = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b || esp_partition_read(p, 4, b, len) != ESP_OK) {
        OUT("@@PSRT {\"fatal\":\"cannot read the bundle\"}\n@@PSRT done refused\n");
        vTaskDelete(NULL);
    }
    b[len] = 0;
    bench(b);
    for (;;) vTaskDelay(1000);
}

void __wrap_app_main(void)
{
    xTaskCreatePinnedToCore(bench_task, "bench", 16384, NULL, 5, NULL, 0);
}
