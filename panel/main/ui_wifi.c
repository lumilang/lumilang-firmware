/* @req PROV-1
 *
 * Joining a network without a second device.
 *
 * The access point and its one page work, and they are still there. But they
 * are a strange thing to ask of somebody standing in front of a panel with a
 * working touchscreen: leave the network you are on, join one named after
 * half a MAC address, type an IP address, and come back. Every part of that
 * is somewhere to get stuck, and none of it is needed on a board that can
 * already show a list and take a keypress.
 *
 * Two pages rather than one screen. A 320x240 panel cannot hold a list, a
 * text field and a keyboard at once, and the smallest board is the one most
 * likely to be set up by hand - so the layout is sized for that one and has
 * room to spare on a 7-inch. Pick a network, then type its password. An open
 * network skips the second page entirely: asking for a password that does not
 * exist is a dead end, and an empty field does not look like one.
 *
 * Nothing here talks to the radio directly. A scan blocks for seconds and this
 * runs on the LVGL task, so the scan is asked for and a timer collects it.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "panel.h"

static lv_obj_t *s_screen, *s_pick, *s_enter;
static lv_obj_t *s_list, *s_status, *s_ta, *s_who, *s_msg, *s_scan_btn;
static lv_timer_t *s_poll;
static char s_ssid[33];

/* The scan, kept where a button handler can reach it. A list button carries
 * only its own index: the text it shows has decorations on it, and the SSID
 * has to reach NVS exactly as the radio reported it. */
static panel_wifi_ap_t s_aps[PANEL_WIFI_SCAN_MAX];
static int             s_aps_n;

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
    s_screen = s_pick = s_enter = NULL;
    s_list = s_status = s_ta = s_who = s_msg = s_scan_btn = NULL;
    /* The poll timer is not deleted here. It is deleted by poll_scan() when
     * the scan it is waiting for finishes, and a scan that is in flight is
     * still in flight - what changes is only that there is nowhere to put the
     * answer, which fill_list() now checks. */
}

/* ------------------------------------------------------------ the two pages */

static void show_pick(void)
{
    lv_obj_remove_flag(s_pick, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_enter, LV_OBJ_FLAG_HIDDEN);
}

static void show_enter(const char *ssid)
{
    lv_label_set_text_fmt(s_who, LV_SYMBOL_WIFI "  %s", ssid);
    lv_textarea_set_text(s_ta, "");
    lv_label_set_text(s_msg, "");
    lv_obj_add_flag(s_pick, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_enter, LV_OBJ_FLAG_HIDDEN);
}

/* ------------------------------------------------------------- provisioning */

/* One tick between saying so and doing it. panel_wifi_provision() restarts the
 * board and does not return, so without the delay the last thing drawn is the
 * keyboard and the panel looks like it crashed on a keypress. */
static void do_join(lv_timer_t *t)
{
    lv_timer_delete(t);
    panel_wifi_provision(s_ssid, lv_textarea_get_text(s_ta));
}

static void on_join(lv_event_t *e)
{
    (void) e;
    lv_label_set_text(s_msg, "Saving, and restarting into it...");
    lv_timer_create(do_join, 600, NULL);
}

/* --------------------------------------------------------------- picking one */

static void on_pick(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    int i = (int) (intptr_t) lv_obj_get_user_data(b);
    if (i < 0 || i >= s_aps_n) {
        return;
    }
    strlcpy(s_ssid, s_aps[i].ssid, sizeof(s_ssid));
    if (s_aps[i].open) {
        lv_label_set_text(s_status, "Saving, and restarting into it...");
        lv_textarea_set_text(s_ta, "");
        lv_timer_create(do_join, 600, NULL);
        return;
    }
    show_enter(s_aps[i].ssid);
}

/* ----------------------------------------------------------------- the scan */

static void fill_list(void)
{
    if (!s_screen) {
        return;                 /* the set has the screen; see forget() */
    }
    s_aps_n = panel_wifi_scan_result(s_aps, PANEL_WIFI_SCAN_MAX);

    lv_obj_clean(s_list);
    for (int i = 0; i < s_aps_n; i++) {
        char label[56];
        /* Signal as three states, not as a number. -67 dBm means nothing to
         * the person holding the panel; "weak" tells them to try the other
         * one. */
        const char *bar = s_aps[i].rssi > -60 ? ""
                        : (s_aps[i].rssi > -75 ? "  (fair)" : "  (weak)");
        /* The precision is not decoration. An SSID is 32 bytes plus a
         * terminator the radio is trusted to have written, and %s on a buffer
         * whose termination the compiler cannot see is an unbounded read as
         * far as it is concerned - which is what -Werror=format-truncation
         * says when this is built for size. Bounding it here makes the worst
         * case 32 + 8 + 8 and provable, and means a scan result that came
         * back unterminated is truncated rather than walked off the end of. */
        snprintf(label, sizeof(label), "%.32s%s%s", s_aps[i].ssid,
                 s_aps[i].open ? "  (open)" : "", bar);
        lv_obj_t *b = lv_list_add_button(s_list, LV_SYMBOL_WIFI, label);
        lv_obj_set_style_text_color(b, lv_color_hex(0xf2f4f8), 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x161a22), 0);
        lv_obj_set_user_data(b, (void *) (intptr_t) i);
        lv_obj_add_event_cb(b, on_pick, LV_EVENT_CLICKED, NULL);
    }
    if (s_aps_n == 0) {
        lv_label_set_text(s_status, "Nothing answered. The radio may still be "
                                    "starting - press Scan again.");
    } else {
        lv_label_set_text_fmt(s_status, "%d network%s. Touch one.",
                              s_aps_n, s_aps_n == 1 ? "" : "s");
    }
    lv_obj_remove_state(s_scan_btn, LV_STATE_DISABLED);
}

static void poll_scan(lv_timer_t *t)
{
    if (panel_wifi_scan_busy()) {
        return;
    }
    lv_timer_delete(t);
    s_poll = NULL;
    fill_list();
}

static void start_scan(void)
{
    if (!s_screen) {
        return;                 /* the set has the screen; see forget() */
    }
    lv_label_set_text(s_status, "Looking for networks...");
    lv_obj_add_state(s_scan_btn, LV_STATE_DISABLED);
    if (!panel_wifi_scan_start()) {
        lv_label_set_text(s_status, "A scan is already running.");
        lv_obj_remove_state(s_scan_btn, LV_STATE_DISABLED);
        return;
    }
    if (!s_poll) {
        s_poll = lv_timer_create(poll_scan, 250, NULL);
    }
}

static void on_scan(lv_event_t *e)
{
    (void) e;
    start_scan();
}

/* The radio starts after the LVGL task exists, so the first scan of a boot can
 * be asked for before there is anything to ask. Waiting a moment is cheaper
 * than plumbing a "the radio is up" signal through to a screen that has a Scan
 * button on it anyway. */
static void first_scan(lv_timer_t *t)
{
    lv_timer_delete(t);
    start_scan();
}

static void on_back(lv_event_t *e)
{
    (void) e;
    show_pick();
}

static void on_skip(lv_event_t *e)
{
    (void) e;
    /* A panel with no network is still a panel: it shows what time it has and
     * says it has none. Refusing to leave this screen would make a board whose
     * router is down unusable, which is worse than what this screen is here to
     * fix. */
    ui_lock_show();
}

/* -------------------------------------------------------------- the building */

static lv_obj_t *row_create(lv_obj_t *parent)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r, 8, 0);
    return r;
}

static lv_obj_t *page_create(lv_obj_t *parent)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_size(p, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_set_style_pad_row(p, 6, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    return p;
}

static lv_obj_t *button_create(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x2c4d8a), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

void *ui_wifi_create(void)
{
    if (s_screen) {
        return s_screen;
    }
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(0x0b0d12), 0);
    lv_obj_set_style_pad_all(s_screen, 8, 0);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);

    /* ---- page one: which network ---- */
    s_pick = page_create(s_screen);

    s_status = lv_label_create(s_pick);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_status, LV_PCT(100));
    lv_obj_set_style_text_color(s_status, lv_color_hex(0x8b95a7), 0);
    lv_label_set_text(s_status, "Looking for networks...");

    s_list = lv_list_create(s_pick);
    lv_obj_set_width(s_list, LV_PCT(100));
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_set_style_bg_color(s_list, lv_color_hex(0x0f1218), 0);
    lv_obj_set_style_border_color(s_list, lv_color_hex(0x232a36), 0);

    lv_obj_t *row = row_create(s_pick);
    s_scan_btn = button_create(row, LV_SYMBOL_REFRESH "  Scan", on_scan);
    button_create(row, "Not now", on_skip);

    /* ---- page two: its password ---- */
    s_enter = page_create(s_screen);
    lv_obj_add_flag(s_enter, LV_OBJ_FLAG_HIDDEN);

    s_who = lv_label_create(s_enter);
    lv_obj_set_style_text_color(s_who, lv_color_hex(0xf2f4f8), 0);
    lv_label_set_text(s_who, "");

    s_ta = lv_textarea_create(s_enter);
    lv_obj_set_width(s_ta, LV_PCT(100));
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_password_mode(s_ta, true);
    lv_textarea_set_placeholder_text(s_ta, "password");
    lv_obj_set_style_bg_color(s_ta, lv_color_hex(0x161a22), 0);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(0xf2f4f8), 0);

    s_msg = lv_label_create(s_enter);
    lv_obj_set_style_text_color(s_msg, lv_color_hex(0x8b95a7), 0);
    lv_label_set_text(s_msg, "");

    lv_obj_t *row2 = row_create(s_enter);
    button_create(row2, "Join", on_join);
    button_create(row2, "Back", on_back);

    /* The keyboard takes what is left of the page and stays there. Popping it
     * up on focus and away on blur is the usual arrangement and it is the
     * wrong one here: this page exists to be typed into, and a layout that
     * moves while somebody is aiming at a key is worse than a smaller field. */
    lv_obj_t *kb = lv_keyboard_create(s_enter);
    lv_obj_set_width(kb, LV_PCT(100));
    lv_obj_set_flex_grow(kb, 1);
    lv_keyboard_set_textarea(kb, s_ta);
    /* The tick on a keyboard means "done", and people press it. */
    lv_obj_add_event_cb(kb, on_join, LV_EVENT_READY, NULL);

    lv_obj_add_event_cb(s_screen, forget, LV_EVENT_DELETE, NULL);

    lv_timer_create(first_scan, 1500, NULL);
    return s_screen;
}

void ui_wifi_show(void)
{
    if (!s_screen) {
        ui_wifi_create();
    }
    show_pick();
    lv_screen_load(s_screen);
}
