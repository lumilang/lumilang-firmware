/* @req HW-1
 *
 * The screen behind the lock screen: the clock, and the things you would want
 * to reach on a panel that is otherwise just showing the time.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "lvgl.h"
#include "panel.h"

static const char *TAG = "ui";

static lv_obj_t *s_screen, *s_time, *s_msg, *s_bar, *s_update_btn;

/* The screen this file owns can be deleted by somebody else, and until now
 * nothing here noticed.
 *
 * lumilang_render() replaces the active screen and deletes the one it replaced,
 * which is right: a document owns the screen while it is on it. What was
 * missing is the other half. These provisioning screens are built once at
 * boot and then handed over to the set - main.c calls ui_lock_show() and then
 * plug_home() - so the first plugin view deletes whichever of them was
 * showing, while this file still holds pointers into it. Its lv_timer keeps
 * firing and writes a label that is not there any more.
 *
 * On the bench it never happened: PANEL_SIM boots straight into the set and
 * none of these screens is ever created. On hardware it happens on every boot
 * of a provisioned board, about a second in, and the failure is a read of
 * freed memory - so it is a crash on a good day and a wrong pixel on a bad
 * one. Found by `harness.py os` (PLG-30), which is the first thing that ever
 * ran this path outside a panel.
 *
 * @req PLG-30 */
static void forget(lv_event_t *e)
{
    (void) e;
    s_screen = s_time = s_msg = s_bar = s_update_btn = NULL;
}

static void redraw(lv_timer_t *t)
{
    (void) t;
    if (!s_screen) {
        return;                 /* the set has the screen; see forget() */
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[16];
    if (tm.tm_year < 120) {
        lv_label_set_text(s_time, "--:--:--");
    } else {
        strftime(buf, sizeof(buf), "%H:%M:%S", &tm);
        lv_label_set_text(s_time, buf);
    }
}

void ui_notify(const char *text)
{
    if (s_msg) {
        lv_label_set_text(s_msg, text);
    }
}

/* Progress arrives from the OTA task, not the LVGL one. LVGL is not thread
 * safe, so the value is stashed and the UI picks it up on its own timer -
 * cheaper and less error-prone than a lock around every widget. */
static volatile int s_pct = -1;
static char s_state[48];

static void ota_progress(int pct, const char *state)
{
    s_pct = pct;
    strlcpy(s_state, state, sizeof(s_state));
}

/* The same sink, reachable from outside, so an update nobody asked for still
 * shows what it is doing. A panel that reboots silently mid-afternoon looks
 * broken; one that says "updating 40%" looks like it is working. */
void ui_ota_progress(int pct, const char *state)
{
    ota_progress(pct, state);
}

static void poll_ota(lv_timer_t *t)
{
    (void) t;
    if (!s_screen || s_pct < 0) {
        return;
    }
    lv_label_set_text(s_msg, s_state);
    lv_bar_set_value(s_bar, s_pct, LV_ANIM_OFF);
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    if (!panel_ota_in_progress()) {
        lv_obj_remove_state(s_update_btn, LV_STATE_DISABLED);
    }
}

static void on_update(lv_event_t *e)
{
    lv_obj_add_state(s_update_btn, LV_STATE_DISABLED);
    ui_notify("checking for an update");
    panel_ota_start(ota_progress);
}

static void on_lock(lv_event_t *e)
{
    ui_lock_show();
}

void *ui_clock_create(void)
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(0x11151d), 0);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);

    s_time = lv_label_create(s_screen);
    lv_obj_set_style_text_font(s_time, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_time, lv_color_hex(0xeaf0f8), 0);
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, 24);

    lv_obj_t *ver = lv_label_create(s_screen);
    lv_label_set_text_fmt(ver, "firmware %s", panel_ota_running_version());
    lv_obj_set_style_text_color(ver, lv_color_hex(0x5b6577), 0);
    lv_obj_align(ver, LV_ALIGN_TOP_MID, 0, 84);

    s_msg = lv_label_create(s_screen);
    lv_label_set_text(s_msg, "");
    lv_obj_set_style_text_color(s_msg, lv_color_hex(0x8b95a7), 0);
    lv_obj_align(s_msg, LV_ALIGN_CENTER, 0, 10);

    s_bar = lv_bar_create(s_screen);
    lv_obj_set_size(s_bar, 220, 8);
    lv_bar_set_range(s_bar, 0, 100);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, 40);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);

    s_update_btn = lv_button_create(s_screen);
    lv_obj_align(s_update_btn, LV_ALIGN_BOTTOM_MID, -70, -16);
    lv_obj_add_event_cb(s_update_btn, on_update, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(s_update_btn);
    lv_label_set_text(l, LV_SYMBOL_DOWNLOAD "  Update");
    lv_obj_center(l);

    lv_obj_t *lock = lv_button_create(s_screen);
    lv_obj_align(lock, LV_ALIGN_BOTTOM_MID, 70, -16);
    lv_obj_add_event_cb(lock, on_lock, LV_EVENT_CLICKED, NULL);
    l = lv_label_create(lock);
    lv_label_set_text(l, LV_SYMBOL_EYE_CLOSE "  Lock");
    lv_obj_center(l);

    lv_obj_add_event_cb(s_screen, forget, LV_EVENT_DELETE, NULL);

    lv_timer_create(redraw, 500, NULL);
    lv_timer_create(poll_ota, 200, NULL);
    return s_screen;
}

void ui_clock_show(void)
{
    if (!s_screen) {
        ui_clock_create();
    }
    lv_screen_load(s_screen);
}

/* SNTP, started once there is a network. The panel is useless as a clock until
 * this lands, and useful as one for years afterwards. */
void ui_clock_sync_time(void)
{
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        ESP_LOGI(TAG, "asking the network what time it is");
    }
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
}
