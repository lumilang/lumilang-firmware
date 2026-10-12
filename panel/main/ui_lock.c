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
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "esp_err.h"
#include "lumilang.h"
#include "panel.h"
#include "panel_gesture.h"
#include "panel_time.h"

static const char *TAG = "ui.lock";

/* `sys.` is the runtime's, everywhere - main.c routes an emit by its prefix
 * rather than by tracking which surface produced it, and
 * plugin/test/test_boundaries.py refuses a plugin document that emits one.
 * These are the panel's own screens, so they are on the system's side of that
 * line. */
#define V_UNLOCK   "sys.unlock"
#define V_NETSETUP "sys.netsetup"

/* Laid out against the smallest panel this project ships (TOUCH.md rule 15).
 * Tokens only, never a hex literal: a document that names roles is re-themed
 * by the token model for free, and one that names colours has to be rewritten.
 *
 * The face is the unlock target and takes everything that is left, because a
 * lock screen with a small target is a lock screen people press four times.
 *
 * The Wi-Fi button used to be *inside* it - a nested target, which LVGL's hit
 * test and uicheck's `check_overlap` both understand - and that is retired,
 * because what separated the two was never a distance. It was the height of
 * the face: nesting puts the small target at the bottom of the big one, so
 * how far a finger aimed at the middle of the face lands from the Wi-Fi
 * button is half the face's height, and that is a different number on every
 * panel. On the 1.43" round it is 16 mm and nobody noticed. On the 1.28"
 * round - 240x240, the smallest glass in TOUCH.md's table - the face is
 * 22.7 mm across, so the gap is 3.0 mm, and an 8 mm contact aimed at the
 * middle of the lock screen reaches the button that opens network setup.
 * TOUCH-3, at that panel and no other.
 *
 * So they are siblings now with 2 mm between them, which is TOUCH.md rule 3's
 * floor written as the distance it is. The face grows into whatever is left
 * after one 7 mm row, so it is still the target that matters at every
 * geometry, and the separation is the same 2 mm on all six panels rather than
 * whatever the diameter happened to leave. It also retires the standing
 * "a touch target inside a touch target" advice, which was the same fact
 * arriving as a suggestion. */
static const char DOC[] =
    "{\"lumilang\":1,\"id\":\"lock\","
    "\"classes\":{"
      "\"clock\":{\"font\":\"title\",\"color\":\"fg\"},"
      "\"sub\":{\"font\":\"label\",\"color\":\"muted\"},"
      "\"hint\":{\"font\":\"caption\",\"color\":\"muted\"},"
      "\"face\":{\"background_color\":\"bg\"},"
      "\"go\":{\"background_color\":\"surface_1\",\"border_radius\":\"1.5mm\",\"color\":\"fg\"}},"
    /* The root is structure, and the face inside it is the target. That is
     * one node more than "the root is the button", and it is what lets the
     * face be pulled in on a round panel: the corners of a circle are not
     * there, and a target that fills a bounding box is describing pixels the
     * glass does not have (TOUCH.md rule 13).
     *
     * The inset on a round panel is a *share* of the glass and not a distance
     * across it. This asked for `pad: 2mm` and that was the wrong kind of
     * number twice over: 2 mm is 12 px at the bench's 150 dpi and 36 px on the
     * 1.43" panel, while the inset the curve actually demands is
     * (1 - 1/sqrt2)/2 of the diameter - 15% - whatever the density is. So the
     * body takes 70% of the box on a round panel, which is TOUCH.md rule 13's
     * inscribed square stated as the proportion it is, and the root centres
     * it. Nothing here is a pixel count and nothing here is a corner.
     *
     * The body carries it rather than the face, because there are two things
     * inside the circle now and they have to be inset together. */
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
      "\"justify\":\"center\",\"align\":\"center\",\"children\":["
      "{\"type\":\"col\",\"id\":\"lock_body\",\"width\":\"fill\",\"height\":\"fill\","
       "\"when\":{\"round\":{\"width\":\"70%\",\"height\":\"70%\"}},"
       "\"gap\":\"2mm\",\"children\":["
      "{\"type\":\"button\",\"id\":\"lock_face\",\"width\":\"fill\","
      "\"height\":\"fill\","
      "\"class\":\"face\",\"padding\":\"1mm\","
      "\"on\":{\"tap\":{\"emit\":\"" V_UNLOCK "\"}},\"children\":["
      /* `center` rather than `space_between`, because this column has two children
       * now and not three: with the network row moved out from under it,
       * `space_between` would pin the hint to the top of the face and the clock to
       * the bottom of it and leave the middle - the part of a lock screen a
       * person actually looks at - empty. */
      "{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"justify\":\"center\","
       "\"align\":\"center\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"id\":\"lock_hint\",\"text\":\"touch to unlock\","
         "\"class\":\"hint\",\"width\":\"fill\",\"text_align\":\"center\"},"
        /* `w: fill` and `text_align`, not `align: center` on the column.
         * This was written when `align` reached LVGL's per-item cross
         * placement and not its track placement, so a column of hugging
         * labels was centred *within the widest of them* and the group sat at
         * the left edge - a renderer bug that read as a layout bug in the
         * document. `align` now drives both (see lumilang.c), so the column form
         * would work; this one is kept because two labels that span the
         * column and centre their own text say the same thing in a way the
         * renderer cannot read two ways, and changing it would move a screen
         * that is already right. */
        "{\"type\":\"col\",\"width\":\"fill\",\"gap\":\"1mm\","
         "\"children\":["
          "{\"type\":\"label\",\"id\":\"lock_time\",\"text\":{\"$\":\"time\"},"
           "\"class\":\"clock\",\"width\":\"fill\",\"text_align\":\"center\"},"
          "{\"type\":\"label\",\"id\":\"lock_date\",\"text\":{\"$\":\"date\"},"
           "\"class\":\"sub\",\"width\":\"fill\",\"text_align\":\"center\"}]}]}]},"
        /* Beside the face, not inside it, and 2 mm away from it - the body's
         * gap. Its own height is the 7 mm floor, so the face gets the whole
         * of the rest at every geometry and nothing here is a placement. */
        "{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\",\"gap\":\"2mm\","
         "\"children\":["
          "{\"type\":\"label\",\"id\":\"lock_net\",\"text\":{\"$\":\"net\"},"
           "\"class\":\"sub\",\"width\":\"fill\"},"
          "{\"type\":\"button\",\"id\":\"lock_wifi\",\"width\":\"12mm\",\"height\":\"7mm\","
           "\"class\":\"go\",\"text\":\"" LV_SYMBOL_WIFI "\","
           "\"on\":{\"tap\":{\"emit\":\"" V_NETSETUP "\"}}}]}]}]}}";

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

static void gone(lv_event_t *e)
{
    (void) e;
    s_scr = NULL;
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
    lumilang_report_t rep;
    esp_err_t err = lumilang_load(DOC, s_state, &rep);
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
