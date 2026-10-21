/* @req UI-120 @req HW-180 @req DEV-47 */
#include "panel_backlight.h"

#include "esp_timer.h"

#include "panel.h"
#include "panel_brightness.h"
#include "panel_gesture.h"

static panel_brightness_t s_brightness;
static bool s_dims;
static int  s_asked;   /* a level another task asked for, 0 for none; exchanged atomically */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static int level_stored(void *context)
{
    (void) context;
    return panel_preference_backlight_load();
}

static bool level_store(void *context, int level)
{
    (void) context;
    return panel_preference_backlight_store(level) == ESP_OK;
}

static void level_show(void *context, int level)
{
    (void) context;
    panel_display_backlight_level(level);
}

static void level_changed(void *context)
{
    (void) context;
    panel_gesture_notify();
}

static const panel_brightness_io_t IO = {NULL, level_stored, level_store, level_show, level_changed};

void panel_backlight_boot(void)
{
    s_dims = panel_display_dims();
    if (s_dims) {
        panel_brightness_start(&s_brightness, &IO);
    }
}

bool panel_backlight_dims(void)
{
    return s_dims;
}

int panel_backlight_level(void)
{
    return s_dims ? s_brightness.level : -1;
}

bool panel_backlight_ask(int level)
{
    if (!s_dims || level < PANEL_BRIGHTNESS_MIN || level > PANEL_BRIGHTNESS_MAX) {
        return false;
    }
    __atomic_store_n(&s_asked, level, __ATOMIC_RELEASE);
    return true;
}

bool panel_backlight_set(int level)
{
    return s_dims && panel_brightness_set(&s_brightness, level);
}

void panel_backlight_dim(bool dim)
{
    if (s_dims) {
        panel_brightness_dim(&s_brightness, dim);
    }
}

void panel_backlight_service(void)
{
    if (!s_dims) {
        return;
    }
    int asked = __atomic_exchange_n(&s_asked, 0, __ATOMIC_ACQ_REL);
    if (asked) {
        panel_brightness_set(&s_brightness, asked);
    }
    panel_brightness_poll(&s_brightness, now_ms());
}

void panel_backlight_flush(void)
{
    if (s_dims) {
        panel_brightness_flush(&s_brightness, now_ms());
    }
}
