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
#include "lvgl.h"
#include "cmp_arm.h"
#if LVGLCMP_ARM_lumilang
#include "lumilang.h"
#else
#include "lumilang_fonts.h"
static const lv_font_t *const FACES[] = {&hearth_display_62, &hearth_numeral_44, &hearth_title_22, &hearth_body_17,
                                         &hearth_label_14, &hearth_caption_12, &icons_regular_24, &icons_fill_24};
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

/* Retired instructions: minstret on the esp32c3, the debug ICOUNT register on the esp32s3 (CCOUNT is not a count
 * there); exact under QEMU -icount (profiling skill). */
static void counter_start(void)
{
#if !CONFIG_IDF_TARGET_ARCH_RISCV
    uint32_t zero = 0, level = 15;
    __asm__ volatile("wsr.icount %0\n wsr.icountlevel %1\n isync" :: "a"(zero), "a"(level));
#endif
}

static uint32_t instructions(void)
{
    uint32_t value;
#if CONFIG_IDF_TARGET_ARCH_RISCV
    __asm__ volatile("csrr %0, minstret" : "=r"(value));
#else
    __asm__ volatile("rsr.icount %0" : "=a"(value));
#endif
    return value;
}

/* A pointer device on both arms; the LumiLang arm hands each sample to LumiLang's touch path, as the panel's read does. */
static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    data->state = LV_INDEV_STATE_RELEASED;
#if LVGLCMP_ARM_lumilang
    lumilang_touch_sample(data->point.x, data->point.y, false, lv_tick_get());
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
#endif
};

#if LVGLCMP_TIER > 0 && LVGLCMP_ARM_raw
void raw_tier_screen(void);
#endif

void app_main(void)
{
    counter_start();
    size_t boot = internal_used();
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
#endif
    size_t ready = internal_used();
    lv_mem_monitor_t pool_at_init;
    pool(&pool_at_init);
    printf("@@CHIP {\"arm\":\"%s\",\"tier\":%d,\"internal_at_boot\":%u,\"internal_after_init\":%u,"
           "\"internal_free\":%u,\"pool_total\":%u,\"pool_used_after_init\":%u}\n",
           arm_name(), LVGLCMP_TIER, (unsigned) boot, (unsigned) ready,
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned) pool_at_init.total_size,
           (unsigned) (pool_at_init.total_size - pool_at_init.free_size));
    for (size_t shot = 0; shot < sizeof SHOTS / sizeof SHOTS[0]; shot++) {
        arm_prepare(SHOTS[shot].screen, SHOTS[shot].count);
        lv_mem_monitor_t pool_before, pool_after;
        pool(&pool_before);
        size_t before = internal_used();
        uint32_t at_start = instructions();
        arm_build();
        uint32_t at_built = instructions();
        lv_obj_invalidate(lv_screen_active());
        s_hash = 2166136261u;
        s_odd = 0;
        lv_refr_now(display);
        uint32_t at_drawn = instructions();
        pool(&pool_after);
        printf("@@SCREEN {\"name\":\"%s\",\"hash\":\"%08lx\",\"odd_bands\":%d,\"build_instructions\":%lu,\"draw_instructions\":%lu,"
               "\"heap\":%d,\"pool\":%d,\"pool_peak\":%u,\"nodes\":%d}\n",
               SHOTS[shot].name, (unsigned long) s_hash, s_odd, (unsigned long) (at_built - at_start), (unsigned long) (at_drawn - at_built),
               (int) (internal_used() - before), (int) ((pool_after.total_size - pool_after.free_size) - (pool_before.total_size - pool_before.free_size)),
               (unsigned) pool_after.max_used, arm_nodes());
        arm_teardown();
        lv_refr_now(display);
        fflush(stdout);
    }
#if LVGLCMP_TIER > 0 && LVGLCMP_ARM_raw
    raw_tier_screen();   /* the widgets of the tier: drawn once, no hash claimed */
    s_hash = 2166136261u;
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(display);
    printf("@@SCREEN {\"name\":\"tier-widgets\",\"hash\":\"%08lx\"}\n", (unsigned long) s_hash);
#endif
    printf("@@DONE\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
