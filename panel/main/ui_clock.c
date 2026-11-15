/* @req HW-1
 * @req UI-10
 *
 * The screen behind the lock screen: the clock, and the things you would want
 * to reach on a panel that is otherwise just showing the time.
 *
 * A LumiLang document, for the reason ui_lock.c's header gives: this screen used
 * to be created once at boot and kept in a file static for the life of the
 * board, which is a third of LVGL's pool spent on a screen nobody was
 * looking at. It is now built from a document when it is shown and deleted by
 * lumilang_load() when something else takes the glass. @req CAP-1
 *
 * The OTA progress that used to be written into a retained bar and a retained
 * label is a value in the state document. panel_ota.c calls
 * ui_ota_progress() from its own task; that still only stashes the value, and
 * the tick below picks it up on the LVGL task, which is the same crossing the
 * old code made for the same reason. What changed is what happens on this
 * side of it: a state key, not a widget pointer.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "builtin_doc.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_input.h"
#include "panel.h"
#include "panel_gesture.h"
#include "panel_time.h"

static const char *TAG = "ui.clock";

#define V_LOCK   "sys.lock"
#define V_UPDATE "sys.update"

#define STATE_MAX 256
static char s_state[STATE_MAX];

static uint64_t s_shown;   /* lumilang_doc_id() of our last render: another id up means the glass is somebody else's */
static char *s_doc;   /* held while the screen is up so a tick does not inflate it again; the tick frees it @req FMT-31 */

/* Progress arrives from the OTA task, not the LVGL one. LVGL is not thread
 * safe, so the value is stashed and the UI picks it up on its own timer -
 * cheaper and less error-prone than a lock around every widget. Unchanged
 * from the version of this file that drew widgets by hand; what changed is
 * that the pickup writes a state key rather than a label. */
static volatile int s_pct = -1;
static char s_msg[64];

static void ota_progress(int pct, const char *state)
{
    s_pct = pct;
    strlcpy(s_msg, state, sizeof(s_msg));
}

/* The same sink, reachable from outside, so an update nobody asked for still
 * shows what it is doing. A panel that reboots silently mid-afternoon looks
 * broken; one that says "updating 40%" looks like it is working. */
void ui_ota_progress(int pct, const char *state)
{
    ota_progress(pct, state);
}

/* A note from anywhere in the application. It has nowhere to go while this
 * screen is not up, which is honest: the old version wrote it into a label on
 * a screen that might not be on the glass, and nobody saw it either. */
void ui_notify(const char *text)
{
    s_pct = s_pct < 0 ? 0 : s_pct;
    strlcpy(s_msg, text, sizeof(s_msg));
}

static void build_state(void)
{
    /* `--:--:--` because panel_time.c said there is no trustworthy time,
     * not because this file did arithmetic on a year. It used to be the
     * second: `tm.tm_year < 120`, written out here and again in ui_lock.c and
     * again in ui_settings.c, three screens each deciding for themselves
     * whether the panel knows what time it is. */
    char hhmmss[16];
    if (!panel_time_format(hhmmss, sizeof(hhmmss), "%H:%M:%S")) {
        snprintf(hhmmss, sizeof(hhmmss), "--:--:--");
    }

    char ver[64], msg[96];
    lumilang_json_escape(ver, sizeof(ver), panel_ota_running_version());
    lumilang_json_escape(msg, sizeof(msg), s_msg);

    snprintf(s_state, sizeof(s_state),
             "{\"time\":\"%s\",\"ver\":\"firmware %s\",\"msg\":\"%s\","
             "\"pct\":%d,\"shown\":%d,\"busy\":%d}",
             hhmmss, ver, msg, s_pct < 0 ? 0 : s_pct, s_pct >= 0 ? 1 : 0,
             panel_ota_in_progress() ? 1 : 0);
}

static void draw(void)
{
    if (!s_doc && !(s_doc = builtin_doc("clock"))) {
        return;
    }
    lumilang_report_t rep;
    esp_err_t err = lumilang_load_local(s_doc, s_state, &rep);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the clock screen did not render (%s) - leaving what is "
                      "on the glass", esp_err_to_name(err));
        return;
    }
    /* @lv-obj-del GS3 draw.arm: lv_obj_add_event_cb -> lumilang_doc_id */
    s_shown = lumilang_doc_id();
}

/* Every half second, so a seconds hand is never more than half a second
 * stale, and skipped entirely while a finger is down.
 *
 * That skip is the one thing a document-per-tick screen has to get right. A
 * re-render replaces the screen and deletes the old one, so a press whose
 * target is deleted between the finger going down and coming up is a press
 * that does nothing - and on a screen showing seconds, a fifth of all presses
 * would span a rebuild. Waiting for the finger costs at most one late second
 * and is the difference between a clock and a clock with two buttons that
 * sometimes ignore you. TOUCH.md rule 6. */
static void tick(lv_timer_t *t)
{
    (void) t;
    if (!s_shown || s_shown != lumilang_doc_id()) {
        free(s_doc);   /* somebody else has the glass: the next show inflates it again */
        s_doc = NULL;
        return;
    }
    if (lumilang_touch_down()) {
        return;
    }
    /* And not while the panel is off. @req UI-13
     *
     * The same guard ui_lock.c carries and for the same reason, which this
     * screen makes even plainer: it rebuilds itself twice a second, so a
     * panel whose off means *stop updating* - a reflective one - would go on
     * refreshing the glass for as long as it had power and never actually be
     * off. Asking the panel rather than keeping a second timer here means
     * there is one timeout in this application and not three. */
    if (!panel_updating()) {
        return;
    }
    build_state();
    draw();
}

void ui_clock_show(void)
{
    static lv_timer_t *s_tick;
    build_state();
    draw();
    if (!s_tick) {
        s_tick = lv_timer_create(tick, 500, NULL);
    }
}

bool ui_clock_event(const char *verb)
{
    if (!verb) {
        return false;
    }
    if (!strcmp(verb, V_LOCK)) {
        ui_lock_show();
        return true;
    }
    if (!strcmp(verb, V_UPDATE)) {
        ui_notify("checking for an update");
        panel_ota_start(ota_progress);
        build_state();
        draw();                       /* say so now, not on the next tick */
        return true;
    }
    return false;
}

/* The SNTP client used to be started from four lines here, called from the
 * Wi-Fi association callback and from nowhere else. It is panel_time.c now:
 * the clock, the zone and the answer to "has anything set it?" are one thing
 * and belong in one file, and this screen is a consumer of it like any
 * other. `time` the capability publishes the same file to a plugin. */
