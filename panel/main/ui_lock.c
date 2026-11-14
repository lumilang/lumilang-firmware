/* @req HW-1
 * @req UI-10
 *
 * The lock screen - what a panel shows when nobody is using it.
 *
 * This is the screen that is on for 23 hours a day, so it is the one that
 * decides what the product looks like. Big time, small everything else, and
 * nothing that moves unless it has to: a panel that animates while idle is a
 * panel someone turns off.
 *
 * It is a LumiLang document, and that is a lifecycle decision before it is a
 * design one. The version of this file that hand-built LVGL widgets kept its
 * screen in a file static from boot until power-off, and so did ui_clock.c
 * and ui_wifi.c: three screens resident for the lifetime of the board, about
 * 40% of LVGL's 64 KB pool, held by screens nobody was looking at. The
 * keypad of the app on top of them then did not fit, and LVGL halted inside
 * LV_ASSERT_MALLOC's `while (1)`. lumilang_load() has always done the right
 * thing for a plugin's view - one screen per render, and the screen it
 * replaced is deleted - and the only reason these three escaped it was that
 * they were not documents. Now they are, so "one screen alive at a time" is
 * true of the whole panel rather than of the part of it a plugin owns.
 *
 * What replaces a retained widget pointer is a state document. The time is
 * not written into a label that has to still exist; it is a value in the
 * state, and a second later the screen is re-rendered from the same document
 * and a new state. When the state has not changed lumilang_load() recognises
 * that and does nothing at all, so an idle lock screen costs one snprintf and
 * two string compares a second and builds no widgets. @req CAP-1
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "builtin_doc.h"
#include "esp_err.h"
#include "lumilang.h"
#include "panel.h"
#include "panel_gesture.h"
#include "panel_time.h"

static const char *TAG = "ui.lock";

/* `sys.` is the runtime's, everywhere: these are the panel's own screens,
 * loaded with lumilang_load_local(), so their verbs reach main.c. */
#define V_UNLOCK   "sys.unlock"
#define V_NETSETUP "sys.netsetup"

#define STATE_MAX 224
static char s_state[STATE_MAX];

/* The screen our last render produced, or NULL once somebody else has taken
 * the glass.
 *
 * This is the whole of what used to be four widget pointers and a forget()
 * callback. A screen belongs to whoever rendered it last: when a plugin's
 * view goes up, lumilang_load() deletes this one and the callback below says
 * so, and the tick stops re-rendering. Nothing here holds a pointer into a
 * tree it does not own, because it holds no pointers into the tree at all.
 * @req PLG-30 */
static lv_obj_t *s_scr;
static char *s_doc;   /* held while the screen is up so a tick does not inflate it again; gone() frees it @req FMT-31 */

static void gone(lv_event_t *e)
{
    (void) e;
    s_scr = NULL;
    free(s_doc);   /* also inside a load of it, which reads a document's text only while parsing it */
    s_doc = NULL;
}

static void build_state(void)
{
    char hhmm[16], date[24];
    /* Before SNTP has answered the clock is 1970, and showing 00:14 as though
     * it were the time is worse than admitting there is no time yet. That
     * judgement is unchanged and it is why the date line is replaced as well
     * as the digits; what changed is who makes it. The test used to be
     * `tm.tm_year < 120` here, and the identical test in ui_clock.c, and the
     * identical test in ui_settings.c. It is panel_time.c's now, once, and
     * this screen draws `--:--` because it was told to. */
    if (!panel_time_format(hhmm, sizeof(hhmm), "%H:%M")) {
        snprintf(hhmm, sizeof(hhmm), "--:--");
        snprintf(date, sizeof(date), "waiting for the network");
    } else {
        panel_time_format(date, sizeof(date), "%a %d %b");
    }

    char ssid[33] = "";
    panel_wifi_ssid(ssid, sizeof(ssid));
    char net[96], esc[80];
    snprintf(net, sizeof(net), "%s  %s  %s",
             panel_wifi_is_connected() ? LV_SYMBOL_WIFI : LV_SYMBOL_WARNING,
             ssid[0] ? ssid : "no network",
             panel_ota_running_version());
    /* An SSID is whatever a router broadcast and a version string is whatever
     * was compiled in; both land inside a JSON string, so both are escaped
     * rather than trusted. A quote in an SSID used to be a label; here it
     * would be a document that does not parse and a screen that does not
     * render, which DEV-9 forbids. */
    lumilang_json_escape(esc, sizeof(esc), net);

    snprintf(s_state, sizeof(s_state),
             "{\"time\":\"%s\",\"date\":\"%s\",\"net\":\"%s\"}",
             hhmm, date, esc);
}

/* Render, and remember which screen came out.
 *
 * The event callback is added only when the screen object actually changed.
 * lumilang_load() answers an unchanged document and state by leaving the
 * screen it already built on the glass, and adding a delete callback on every
 * tick to a screen that lives for hours would be a list that grows once a
 * second - the shape of leak this file was rewritten to remove. */
static void draw(void)
{
    if (!s_doc && !(s_doc = builtin_doc("lock"))) {
        return;
    }
    lumilang_report_t rep;
    esp_err_t err = lumilang_load_local(s_doc, s_state, &rep);
    if (err != ESP_OK) {
        /* DEV-9: whatever is on the glass stays on it. A refused render is
         * not a reason to show a person a black rectangle. */
        ESP_LOGE(TAG, "the lock screen did not render (%s) - leaving what is "
                      "on the glass", esp_err_to_name(err));
        return;
    }
    lv_obj_t *now = lv_screen_active();
    if (now != s_scr) {
        s_scr = now;
        lv_obj_add_event_cb(now, gone, LV_EVENT_DELETE, NULL);
    }
}

/* Once a second, and free when nothing moved. */
static void tick(lv_timer_t *t)
{
    (void) t;
    if (!s_scr || s_scr != lv_screen_active()) {
        return;                  /* somebody else has the glass; see gone() */
    }
    /* And not at all while the panel is off. @req UI-13
     *
     * This is the one screen in the tree that redraws itself on a timer, so
     * it is the one that decides whether "off means stop updating" is true.
     * On a backlit panel the cost of ignoring this is a minute's work an hour
     * behind a dark screen; on a reflective one, where off is *only* the
     * updates stopping, a clock that kept ticking would mean the panel never
     * went off at all - it would go on refreshing the glass, visibly, for as
     * long as it had power. The state is the panel's own answer rather than a
     * second timer of this file's, so there is one timeout and not two. */
    if (!panel_updating()) {
        return;
    }
    build_state();
    draw();
}

void ui_lock_show(void)
{
    static lv_timer_t *s_tick;
    build_state();
    draw();
    if (!s_tick) {
        s_tick = lv_timer_create(tick, 1000, NULL);
    }
}

bool ui_lock_event(const char *verb)
{
    if (!verb) {
        return false;
    }
    if (!strcmp(verb, V_UNLOCK)) {
        ui_clock_show();
        return true;
    }
    if (!strcmp(verb, V_NETSETUP)) {
        ui_wifi_show();
        return true;
    }
    return false;
}
