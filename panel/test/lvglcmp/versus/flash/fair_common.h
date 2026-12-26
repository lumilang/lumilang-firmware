#pragma once
/* What both flash programs do alike: a band buffer flushed into a hash and, for a screenshot, printed as runs. */
#include <stdio.h>
#include "esp_heap_caps.h"
#include "lvgl.h"

#define WIDTH 480
#define HEIGHT 320
#define BAND_ROWS 16

static uint8_t s_band[WIDTH * BAND_ROWS * 2];
static uint32_t s_hash, s_tick_ms;
static bool s_print_rows;

static void flush_band(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    const uint16_t *colours = (const uint16_t *) pixels;
    int32_t width = lv_area_get_width(area);
    size_t bytes = (size_t) lv_area_get_size(area) * 2;
    for (size_t index = 0; index < bytes; index++) s_hash = (s_hash ^ pixels[index]) * 16777619u;
    for (int32_t y = area->y1; s_print_rows && y <= area->y2; y++) {
        const uint16_t *row = colours + (size_t) (y - area->y1) * (size_t) width;
        printf("@@ROW %d %d", (int) y, (int) area->x1);
        for (int32_t x = 0; x < width;) {
            int32_t run = 1;
            while (x + run < width && row[x + run] == row[x]) run++;
            printf(" %x*%d", row[x], (int) run);
            x += run;
        }
        printf("\n");
    }
    lv_display_flush_ready(display);
}

/* What is in use now: internal heap and LVGL's pool. */
static inline size_t ram_used(void)
{
    lv_mem_monitor_t pool;
    lv_mem_monitor(&pool);
    return heap_caps_get_total_size(MALLOC_CAP_INTERNAL) - heap_caps_get_free_size(MALLOC_CAP_INTERNAL) + pool.total_size - pool.free_size;
}

static uint32_t tick_ms(void) { return s_tick_ms; }

static lv_display_t *open_display(void)
{
    lv_init();
    lv_tick_set_cb(tick_ms);
    lv_display_t *display = lv_display_create(WIDTH, HEIGHT);
    lv_display_set_flush_cb(display, flush_band);
    lv_display_set_buffers(display, s_band, NULL, sizeof s_band, LV_DISPLAY_RENDER_MODE_PARTIAL);
    return display;
}

static void shot_open(const char *name)
{
    s_hash = 2166136261u;
    s_print_rows = true;
    printf("@@SHOT %s\n", name);
}

static void shot_close(const char *name)
{
    s_print_rows = false;
    printf("@@FAIR {\"screen\":\"%s\",\"hash\":\"%08lx\"}\n", name, (unsigned long) s_hash);
}
