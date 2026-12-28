/* The lvglcmp driver on a chip: one display of 480x320 RGB565 drawn in 16-row bands, each screen of the tier built
 * and drawn once, the framebuffer hashed band by band in raster order (FNV-1a over the RGB565 bytes), and for each
 * screen the instructions of the build and of the first draw, the internal heap and the LVGL pool it holds. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "../../../../../tools/bench_counter.h"
#include "lvgl.h"
#include "cmp_arm.h"
#ifdef LVGLCMP_PEAK
#include "ram_peak.h"
#endif
#if LVGLCMP_ARM_lumilang
#include "lumilang.h"
#else
#include "lumilang_fonts.h"
static const lv_font_t *const FACES[] = {&hearth_display_62, &hearth_numeral_44, &hearth_title_22, &hearth_body_17,
                                         &hearth_label_14, &hearth_caption_12, &icons_regular_24, &icons_fill_24};
#ifdef LVGLCMP_PEAK   /* versus.py: the faces the LumiLang program links beside those, so both link the same (same_faces) */
LV_FONT_DECLARE(mono_d_title_22)
LV_FONT_DECLARE(mono_d_body_18)
LV_FONT_DECLARE(mono_d_label_14)
LV_FONT_DECLARE(mono_d_caption_12)
LV_FONT_DECLARE(mono_d_numeral_32)
LV_FONT_DECLARE(mono_d_display_64)
static const lv_font_t *const MORE_FACES[] = {&lv_font_montserrat_14, &mono_d_title_22, &mono_d_body_18, &mono_d_label_14,
                                              &mono_d_caption_12, &mono_d_numeral_32, &mono_d_display_64};
#endif
#endif

#define WIDTH 480
#define HEIGHT 320
#define BAND 16

static uint8_t s_band[WIDTH * BAND * 2];
static uint32_t s_hash;
static int s_odd;

static void flush_band(lv_display_t *display, const lv_area_t *area, uint8_t *px)
{
    if (area->x1 != 0 || area->x2 != WIDTH - 1) s_odd++;   /* a band that is not a full row breaks the raster order */
    size_t bytes = (size_t) lv_area_get_size(area) * 2;
    for (size_t index = 0; index < bytes; index++) s_hash = (s_hash ^ px[index]) * 16777619u;
    lv_display_flush_ready(display);
}

/* A pointer device on both arms; the LumiLang arm hands each sample to LumiLang's touch path, as the panel's read does. */
static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    data->state = LV_INDEV_STATE_RELEASED;
#if LVGLCMP_ARM_lumilang
    lumilang_input(data->point.x, data->point.y, false, lv_tick_get());
#endif
}

static uint32_t tick_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

static size_t internal_used(void)
{
    return heap_caps_get_total_size(MALLOC_CAP_INTERNAL) - heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
}

static void pool(lv_mem_monitor_t *monitor) { lv_mem_monitor(monitor); }

typedef struct { cmp_screen_t screen; int count; const char *name; } shot_t;

static const shot_t SHOTS[] = {
    {SCREEN_VALUE, 1, "value"},
#if LVGLCMP_TIER > 0
    {SCREEN_GRID, 24, "grid24"},
    {SCREEN_LIST, 50, "list50"},
    {SCREEN_SCALE41, 1, "scale41"},
#ifdef LVGLCMP_ONLY   /* versus/versus.py: how a list grows */
    {SCREEN_LIST, 10, "list10"},
    {SCREEN_LIST, 200, "list200"},
    {SCREEN_BUTTONS, 12, "buttons"},
#endif
#endif
};

#if LVGLCMP_ARM_raw
void raw_tier_screen(void);
#endif

void app_main(void)
{
    size_t boot = internal_used();
#ifdef LVGLCMP_PEAK
    heap_caps_monitor_local_minimum_free_size_start();
#endif
    lv_init();
    lv_tick_set_cb(tick_ms);
    lv_display_t *display = lv_display_create(WIDTH, HEIGHT);
    lv_display_set_flush_cb(display, flush_band);
    lv_display_set_buffers(display, s_band, NULL, sizeof s_band, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, touch_read);
    lv_indev_set_display(touch, display);
    arm_init();
#if !LVGLCMP_ARM_lumilang
    for (size_t index = 0; index < sizeof FACES / sizeof FACES[0]; index++) s_odd += FACES[index]->line_height < 0;   /* links each face */
#ifdef LVGLCMP_PEAK
    for (size_t index = 0; index < sizeof MORE_FACES / sizeof MORE_FACES[0]; index++) s_odd += MORE_FACES[index]->line_height < 0;
#endif
#endif
    size_t ready = internal_used();
    lv_mem_monitor_t pool_at_init;
    pool(&pool_at_init);
    printf("@@CHIP {\"arm\":\"%s\",\"tier\":%d,\"internal_at_boot\":%u,\"internal_after_init\":%u,"
           "\"internal_free\":%u,\"pool_total\":%u,\"pool_used_after_init\":%u}\n",
           arm_name(), LVGLCMP_TIER, (unsigned) boot, (unsigned) ready,
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned) pool_at_init.total_size,
           (unsigned) (pool_at_init.total_size - pool_at_init.free_size));
#ifdef LVGLCMP_PEAK   /* the most that starting took: the heap's and the pool's own high-water marks */
    printf("@@INIT {\"heap_peak\":%u,\"pool_peak\":%u}\n",
           (unsigned) (heap_caps_get_total_size(MALLOC_CAP_INTERNAL) - heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
           (unsigned) pool_at_init.max_used);
    heap_caps_monitor_local_minimum_free_size_stop();
#endif
    for (size_t shot = 0; shot < sizeof SHOTS / sizeof SHOTS[0]; shot++) {
#ifdef LVGLCMP_ONLY
        if (strcmp(SHOTS[shot].name, LVGLCMP_ONLY)) continue;
#endif
        arm_prepare(SHOTS[shot].screen, SHOTS[shot].count);
        lv_mem_monitor_t pool_before, pool_after;
        pool(&pool_before);
        size_t before = internal_used();
#ifdef LVGLCMP_PEAK
        const size_t both_before = peak_start();
#endif
        uint32_t start = region_open();
        arm_build();
        const uint32_t built = region_close(start, "SCREEN", SHOTS[shot].name);
        start = region_open();
        lv_obj_invalidate(lv_screen_active());
        s_hash = 2166136261u;
        s_odd = 0;
        arm_frame();
        const uint32_t drawn = region_close(start, "SCREEN", SHOTS[shot].name);
        pool(&pool_after);
#ifdef LVGLCMP_PEAK
        printf("@@PEAK {\"name\":\"%s\",\"peak\":%u}\n", SHOTS[shot].name, (unsigned) peak_stop(both_before));
#endif
        printf("@@SCREEN {\"name\":\"%s\",\"hash\":\"%08lx\",\"odd_bands\":%d,\"build_instructions\":%lu,\"draw_instructions\":%lu,"
               "\"heap\":%d,\"pool\":%d,\"pool_peak\":%u,\"nodes\":%d}\n",
               SHOTS[shot].name, (unsigned long) s_hash, s_odd, (unsigned long) built, (unsigned long) drawn,
               (int) (internal_used() - before), (int) ((pool_after.total_size - pool_after.free_size) - (pool_before.total_size - pool_before.free_size)),
               (unsigned) pool_after.max_used, arm_nodes());
        arm_teardown();
        arm_frame();
        fflush(stdout);
    }
#if LVGLCMP_ARM_raw
    raw_tier_screen();   /* the widgets of the tier: drawn once, no hash claimed */
    s_hash = 2166136261u;
    lv_obj_invalidate(lv_screen_active());
    arm_frame();
    printf("@@SCREEN {\"name\":\"tier-widgets\",\"hash\":\"%08lx\"}\n", (unsigned long) s_hash);
#endif
    printf("@@DONE\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
