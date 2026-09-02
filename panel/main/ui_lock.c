/* @req HW-1
 *
 * The lock screen - what a panel shows when nobody is using it.
 *
 * This is the screen that is on for 23 hours a day, so it is the one that
 * decides what the product looks like. Big time, small everything else, and
 * nothing that moves unless it has to: a panel that animates while idle is a
 * panel someone turns off.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"
#include "panel.h"

static lv_obj_t *s_screen, *s_time, *s_date, *s_status;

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
    s_screen = s_time = s_date = s_status = NULL;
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
    /* Before SNTP has answered the clock is 1970, and showing 00:14 as though
     * it were the time is worse than admitting there is no time yet. */
    if (tm.tm_year < 120) {
        lv_label_set_text(s_time, "--:--");
        lv_label_set_text(s_date, "waiting for the network");
    } else {
        strftime(buf, sizeof(buf), "%H:%M", &tm);
        lv_label_set_text(s_time, buf);
        strftime(buf, sizeof(buf), "%a %d %b", &tm);
        lv_label_set_text(s_date, buf);
    }

    char ssid[33] = "";
    panel_wifi_ssid(ssid, sizeof(ssid));
    lv_label_set_text_fmt(s_status, "%s  %s  %s",
                          panel_wifi_is_connected() ? LV_SYMBOL_WIFI : LV_SYMBOL_WARNING,
                          ssid[0] ? ssid : "no network - tap " LV_SYMBOL_WIFI,
                          panel_ota_running_version());
}

static void unlock(lv_event_t *e)
{
    (void) e;
    ui_clock_show();
}

static void open_wifi(lv_event_t *e)
{
    (void) e;
    ui_wifi_show();
}

void *ui_lock_create(void)
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(0x0b0d12), 0);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);

    s_time = lv_label_create(s_screen);
    lv_obj_set_style_text_font(s_time, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_time, lv_color_hex(0xf2f4f8), 0);
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, -24);

    s_date = lv_label_create(s_screen);
    lv_obj_set_style_text_color(s_date, lv_color_hex(0x8b95a7), 0);
    lv_obj_align_to(s_date, s_time, LV_ALIGN_OUT_BOTTOM_MID, 0, 8);

    s_status = lv_label_create(s_screen);
    lv_obj_set_style_text_color(s_status, lv_color_hex(0x5b6577), 0);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_MID, 0, -10);

    /* The way back to Wi-Fi setup. It has to be a target of its own rather
     * than a gesture on the status line: the whole screen is the unlock
     * button, so anything sharing it would be a race between two handlers. */
    lv_obj_t *wifi = lv_button_create(s_screen);
    lv_obj_set_style_bg_color(wifi, lv_color_hex(0x161a22), 0);
    lv_obj_set_style_border_width(wifi, 0, 0);
    lv_obj_align(wifi, LV_ALIGN_BOTTOM_RIGHT, -8, -8);
    lv_obj_t *wl = lv_label_create(wifi);
    lv_label_set_text(wl, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_color(wl, lv_color_hex(0x8b95a7), 0);
    lv_obj_center(wl);
    lv_obj_add_event_cb(wifi, open_wifi, LV_EVENT_CLICKED, NULL);

    lv_obj_t *hint = lv_label_create(s_screen);
    lv_label_set_text(hint, "touch to unlock");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x3d4757), 0);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 12);

    /* The whole screen is the button. A lock screen with a small target is a
     * lock screen people press four times. */
    lv_obj_add_flag(s_screen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_screen, unlock, LV_EVENT_CLICKED, NULL);

    lv_obj_add_event_cb(s_screen, forget, LV_EVENT_DELETE, NULL);

    lv_timer_create(redraw, 1000, NULL);
    redraw(NULL);
    return s_screen;
}

void ui_lock_show(void)
{
    if (!s_screen) {
        ui_lock_create();
    }
    lv_screen_load(s_screen);
}
