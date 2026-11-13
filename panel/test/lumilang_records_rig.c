/* lumilang_records_rig.h over the real host LVGL. @req UI-157 */
#include <stdlib.h>

#include "lvgl.h"
#include "lumilang_icons.h"
#include "images/icons_compiled.h"
#include "lumilang_records_rig.h"

static uint32_t s_now = 1000;
static lv_display_t *s_display;
static uint8_t *s_pixels;

static uint32_t clock_read(void) { return s_now; }

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void) area;
    (void) pixels;
    lv_display_flush_ready(display);
}

void rig_boot(int32_t width, int32_t height)
{
    if (!lv_is_initialized()) {
        lv_init();
        lv_tick_set_cb(clock_read);
    }
    if (s_display) lv_display_delete(s_display);
    lv_theme_default_deinit();   /* else lv_display_create() keeps the last display's theme paddings */
    free(s_pixels);
    uint32_t bytes = (uint32_t) width * (uint32_t) height * 2u;
    s_pixels = malloc(bytes);
    s_display = lv_display_create(width, height);
    lv_display_set_color_format(s_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_display, flush);
    lv_display_set_buffers(s_display, s_pixels, NULL, bytes, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_default(s_display);
    lumilang_icons_set(&icons_compiled);
}
