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
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_input.h"
#include "panel.h"
#include "panel_gesture.h"
#include "panel_time.h"

static const char *TAG = "ui.clock";

#define V_LOCK   "sys.lock"
#define V_UPDATE "sys.update"

/* Tokens only. The bar and the message are in the document whether or not
 * there is an update running - `hidden` is a binding on the state, so an
 * update starting is a state change and not a different document. That is
 * what keeps the two renders comparable: same document, same size class,
 * different state, and SPEC.md section 9's determinism rule still holds. */
static const char DOC[] =
    "{\"lumilang\":1,\"id\":\"clock\","
    "\"classes\":{"
      "\"clock\":{\"font\":\"title\",\"color\":\"fg\"},"
      "\"sub\":{\"font\":\"label\",\"color\":\"muted\"},"
      /* `on_accent` and not `background_color`. The two are near-black in a dark theme and
       * the difference is invisible in a screenshot, but only one of them is
       * *chosen* against the accent: lumilang_theme.c decides `on_accent` per
       * direction, mode and display so that `on_accent/accent` clears the
       * floor the theme states for it, and `background_color` is the ground a page is
       * painted on and is graded against `fg` and `muted`. Naming `background_color` here
       * asked for a foreground on a surface it does not belong to, and it
       * measured Lc 66.6 against a floor of 75 - a whole class of primary
       * button that was legible against the hard-coded tokens this predates
       * and is not against Hearth's. UI-11. */
      "\"go\":{\"background_color\":\"accent\",\"border_radius\":\"1.5mm\",\"color\":\"on_accent\"},"
      "\"alt\":{\"background_color\":\"surface_1\",\"border_radius\":\"1.5mm\",\"color\":\"fg\"}},"
    /* The extra inset on a round panel is the inscribed square: about 70% of
     * the diameter is the budget, not the bounding box, and the two buttons
     * along the bottom are exactly what falls off the curve without it.
     * TOUCH.md rule 13.
     *
     * This said `pad: 3mm` and the comment above it was already right about
     * the geometry - which is how it went unnoticed that a millimetre cannot
     * express it. The inscribed square is a *share* of the diameter, the same
     * share on every panel; 3 mm is 18 px on the bench and 54 px on the 1.43"
     * round, and what the curve wants there is 68. So the body takes 70% of
     * the box when the panel is round and the root centres it, which is the
     * proportion rule 13 states, at any density. The body is one node and it
     * exists so that no child of it has to know the shape of the glass. */
    /* And the body scrolls, which is the other half of the same statement.
     * Fitting the inscribed square is not a promise this screen can make: at
     * 240x240 the square is 21 mm across and what is in here is a clock, a
     * version line, a message, a progress bar and two buttons at the 7 mm
     * floor. It came to 136 px of content in 126 px of box, so the Update and
     * Lock buttons were laid out 4 px past the bottom and clipped there -
     * drawn, short of the floor, and never reachable, because a pinned
     * container shows what fits and loses the rest.
     *
     * `scroll: "y"` makes the overflow a drag away instead of gone, which is
     * the answer SPEC.md section 6 gives and the one ui_settings.c's sheet
     * already takes. On every other panel there is nothing to scroll and
     * nothing changes. The id is what makes it safe on this screen
     * in particular: lumilang.c keeps a scrolling view's offset by id across a
     * re-render, and this one re-renders every second, so without it a person
     * reaching for Lock would be scrolled back to the top a tick later. */
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":\"1mm\","
      "\"justify\":\"center\",\"align\":\"center\",\"children\":["
      "{\"type\":\"col\",\"id\":\"clk_body\",\"width\":\"fill\",\"height\":\"fill\","
      "\"when\":{\"round\":{\"width\":\"70%\",\"height\":\"70%\"}},\"scroll\":\"y\","
      "\"gap\":\"1mm\",\"align\":\"center\",\"children\":["
      "{\"type\":\"label\",\"id\":\"clk_time\",\"text\":{\"$\":\"time\"},"
       "\"class\":\"clock\"},"
      "{\"type\":\"label\",\"id\":\"clk_ver\",\"text\":{\"$\":\"ver\"},"
       "\"class\":\"sub\"},"
      "{\"type\":\"spacer\"},"
      "{\"type\":\"label\",\"id\":\"clk_msg\",\"text\":{\"$\":\"msg\"},"
       "\"class\":\"sub\",\"width\":\"fill\",\"max_lines\":2,\"text_align\":\"center\"},"
      "{\"type\":\"bar\",\"id\":\"clk_bar\",\"width\":\"fill\",\"height\":8,"
       "\"hidden\":{\"$\":\"shown\",\"eq\":0},"
       "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}},"
      "{\"type\":\"spacer\"},"
      "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"2mm\",\"children\":["
        "{\"type\":\"button\",\"id\":\"clk_update\",\"width\":\"fill\",\"height\":\"7mm\","
         "\"class\":\"go\",\"text\":\"" LV_SYMBOL_DOWNLOAD "  Update\","
         "\"disabled\":{\"$\":\"busy\",\"eq\":1},"
         "\"on\":{\"tap\":{\"emit\":\"" V_UPDATE "\"}}},"
        "{\"type\":\"button\",\"id\":\"clk_lock\",\"width\":\"fill\",\"height\":\"7mm\","
         "\"class\":\"alt\",\"text\":\"" LV_SYMBOL_EYE_CLOSE "  Lock\","
         "\"on\":{\"tap\":{\"emit\":\"" V_LOCK "\"}}}]}]}]}}";

#define STATE_MAX 256
static char s_state[STATE_MAX];

static lv_obj_t *s_scr;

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

static void gone(lv_event_t *e)
{
    (void) e;
    s_scr = NULL;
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
    lumilang_report_t rep;
    esp_err_t err = lumilang_load_local(DOC, s_state, &rep);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the clock screen did not render (%s) - leaving what is "
                      "on the glass", esp_err_to_name(err));
        return;
    }
    lv_obj_t *now = lv_screen_active();
    if (now != s_scr) {
        s_scr = now;
        lv_obj_add_event_cb(now, gone, LV_EVENT_DELETE, NULL);
    }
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
    if (!s_scr || s_scr != lv_screen_active() || lumilang_touch_down()) {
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
