/* @req PROV-1
 * @req UI-10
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
 *
 * ------------------------------------------------------------------------
 * Which half of this is a document, and why the other half is not.
 *
 * Page one - the list - is a LumiLang document. It is the page a board comes up
 * on when it has no credentials, so it was the page that used to sit in a
 * file static for the life of the board holding a slice of LVGL's pool; it is
 * also a list, which is exactly what `each` over a state array is for. The
 * networks are state, the row is a template, and a re-scan is a state update.
 *
 * Page two - the passphrase - is not, and cannot be. LumiLang v1 has eight node
 * types (SPEC.md section 2) and none of them is a text field or a keyboard,
 * so there is no document that says "type here". The two ways to pretend
 * otherwise are both worse than saying so: a keypad built out of forty
 * `button` nodes would be forty of the sixty widgets this pool holds - the
 * budget CAP-1 exists to defend, spent on the screen that least needs it -
 * and at 320 px wide each key would be 4.8 mm, well under TOUCH.md rule 1's
 * 7 mm floor, so uicheck would fail every one of them. A `textarea` and a
 * `keyboard` node type is a change to the format and belongs with the other
 * LumiLang gaps, not here.
 *
 * So page two stays LVGL - but not resident. It is built when it is opened,
 * it replaces and deletes the screen it came from, and the next render
 * deletes it. One screen alive at a time is a property of this file either
 * way; being a document is what makes a screen themeable and gradeable, and
 * page two is honestly neither yet. @req CAP-1
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_colors.h"
#include "panel.h"

static const char *TAG = "ui.wifi";

#define V_SCAN "sys.wifi.scan"
#define V_SKIP "sys.wifi.skip"
#define V_PICK "sys.wifi.pick."          /* + the index into s_aps */

/* Eight rows. `each`'s `max` is what the budget is counted against - the
 * template once per `max`, because that is what the pool sees - so this is a
 * number with a cost rather than a convenience. Eight rows is sixteen widgets
 * and covers every network a person in a flat can see; PANEL_WIFI_SCAN_MAX is
 * sixteen and the ones past eight are reported in the status line rather than
 * drawn. */
#define WIFI_ROWS 8

static const char DOC[] =
    "{\"lumilang\":1,\"id\":\"wifi\","
    "\"classes\":{"
      "\"sub\":{\"font\":\"label\",\"color\":\"muted\"},"
      "\"ap\":{\"background_color\":\"surface_1\",\"border_radius\":\"1.5mm\",\"color\":\"fg\"},"
      /* `on_accent`, not `background_color`: the token the theme *chooses* against the
       * accent, rather than the ground a page is painted on. See the same
       * style in ui_clock.c for what naming `background_color` here measured at. UI-11. */
      "\"go\":{\"background_color\":\"accent\",\"border_radius\":\"1.5mm\",\"color\":\"on_accent\"},"
      "\"alt\":{\"background_color\":\"surface_1\",\"border_radius\":\"1.5mm\",\"color\":\"fg\"}},"
    /* On a round panel the content is the inscribed square - 70% of the
     * diameter, TOUCH.md rule 13 - and that is a proportion of the glass and
     * not a distance across it. `pad: 3mm` was here and could not be right at
     * two densities at once: it is 18 px on the bench and 54 px on the 1.43"
     * round, where the curve wants 68. The body takes the share instead, the
     * root centres it, and the Scan/Not now row stops hanging off the rim.
     * See ui_clock.c, which had the same line and the same fault. */
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":\"1mm\","
      "\"justify\":\"center\",\"align\":\"center\",\"children\":["
      "{\"type\":\"col\",\"id\":\"wifi_body\",\"width\":\"fill\",\"height\":\"fill\","
      "\"when\":{\"round\":{\"width\":\"70%\",\"height\":\"70%\"}},"
      "\"gap\":\"2mm\",\"children\":["
      "{\"type\":\"label\",\"id\":\"wifi_status\",\"text\":{\"$\":\"status\"},"
       "\"class\":\"sub\",\"width\":\"fill\",\"max_lines\":2},"
      /* 2 mm between rows, which is TOUCH.md rule 3's floor and not a
       * margin: adjacent 7 mm targets one millimetre apart are a list where
       * a mis-aim joins the wrong network, and joining the wrong network is
       * a restart away from being noticed. */
      "{\"type\":\"col\",\"id\":\"wifi_list\",\"width\":\"fill\",\"height\":\"fill\","
       "\"gap\":\"2mm\",\"scroll\":\"y\",\"scroll_snap\":\"child\","
       "\"each\":{\"$\":\"aps\",\"limit\":8},\"children\":["
        "{\"type\":\"button\",\"id\":\"wifi_ap\",\"width\":\"fill\",\"height\":\"7mm\","
         "\"class\":\"ap\",\"text\":{\"$\":\".label\"},"
         "\"on\":{\"tap\":{\"emit\":{\"$\":\".verb\"}}}}]},"
      "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"2mm\",\"children\":["
        "{\"type\":\"button\",\"id\":\"wifi_scan\",\"width\":\"fill\",\"height\":\"7mm\","
         "\"class\":\"go\",\"text\":\"" LV_SYMBOL_REFRESH "  Scan\","
         "\"disabled\":{\"$\":\"scanning\",\"eq\":1},"
         "\"on\":{\"tap\":{\"emit\":\"" V_SCAN "\"}}},"
        "{\"type\":\"button\",\"id\":\"wifi_skip\",\"width\":\"fill\",\"height\":\"7mm\","
         "\"class\":\"alt\",\"text\":\"Not now\","
         "\"on\":{\"tap\":{\"emit\":\"" V_SKIP "\"}}}]}]}]}}";

/* The state is the scan. Eight rows, each carrying a label and the verb its
 * button emits, both of which are strings from a radio and are escaped rather
 * than trusted. Held only for the render that parses it. */
#define STATE_MAX 2560

static lv_obj_t *s_scr;                  /* the picker, while it is ours */
static lv_timer_t *s_poll;
static bool s_scanning;
static char s_status[96] = "Looking for networks...";

/* The scan, kept where a verb handler can reach it. A row's verb carries only
 * an index: the label has decorations on it, and the SSID has to reach NVS
 * exactly as the radio reported it. */
static panel_wifi_ap_t s_aps[PANEL_WIFI_SCAN_MAX];
static int             s_aps_n;
static char            s_ssid[33];

/* ---------------------------------------------------------------- page one */

static void gone(lv_event_t *e)
{
    (void) e;
    s_scr = NULL;
}

static void build_state(char *out)
{
    char esc[224];
    lumilang_json_escape(esc, sizeof(esc), s_status);
    int n = snprintf(out, STATE_MAX, "{\"status\":\"%s\",\"aps\":[", esc);

    int rows = s_aps_n < WIFI_ROWS ? s_aps_n : WIFI_ROWS;
    for (int i = 0; i < rows && n > 0 && n < STATE_MAX; i++) {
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
         * says when this is built for size. */
        snprintf(label, sizeof(label), "%s  %.32s%s%s", LV_SYMBOL_WIFI,
                 s_aps[i].ssid, s_aps[i].open ? "  (open)" : "", bar);
        lumilang_json_escape(esc, sizeof(esc), label);
        n += snprintf(out + n, STATE_MAX - n,
                      "%s{\"label\":\"%s\",\"verb\":\"" V_PICK "%d\"}",
                      i ? "," : "", esc, i);
    }
    if (n > 0 && n < STATE_MAX) {
        snprintf(out + n, STATE_MAX - n, "],\"scanning\":%d}",
                 s_scanning ? 1 : 0);
    }
}

static void draw(void)
{
    char *state = malloc(STATE_MAX);
    if (!state) {
        ESP_LOGE(TAG, "no room to draw the network picker - leaving what is on the glass");
        return;
    }
    build_state(state);
    lumilang_report_t rep;
    esp_err_t err = lumilang_load_local(DOC, state, &rep);
    free(state);
    if (err != ESP_OK) {
        /* DEV-9: leave whatever is on the glass. A board that cannot draw the
         * network picker is still a board somebody can read the time on. */
        ESP_LOGE(TAG, "the network picker did not render (%s) - leaving what "
                      "is on the glass", esp_err_to_name(err));
        return;
    }
    if (rep.truncated) {
        ESP_LOGW(TAG, "%d network(s) past the %d this page draws", rep.truncated,
                 WIFI_ROWS);
    }
    lv_obj_t *now = lv_screen_active();
    if (now != s_scr) {
        s_scr = now;
        lv_obj_add_event_cb(now, gone, LV_EVENT_DELETE, NULL);
    }
}

static void redraw(void)
{
    if (!s_scr || s_scr != lv_screen_active()) {
        return;                    /* somebody else has the glass; see gone() */
    }
    draw();
}

/* ----------------------------------------------------------------- the scan */

static void take_scan(void)
{
    s_aps_n = panel_wifi_scan_result(s_aps, PANEL_WIFI_SCAN_MAX);
    s_scanning = false;
    if (s_aps_n == 0) {
        snprintf(s_status, sizeof(s_status),
                 "Nothing answered. The radio may still be starting - press "
                 "Scan again.");
    } else if (s_aps_n > WIFI_ROWS) {
        snprintf(s_status, sizeof(s_status),
                 "%d networks, strongest %d shown. Touch one.", s_aps_n,
                 WIFI_ROWS);
    } else {
        snprintf(s_status, sizeof(s_status), "%d network%s. Touch one.",
                 s_aps_n, s_aps_n == 1 ? "" : "s");
    }
    redraw();
}

static void poll_scan(lv_timer_t *t)
{
    if (panel_wifi_scan_busy()) {
        return;
    }
    lv_timer_delete(t);
    s_poll = NULL;
    take_scan();
}

static void start_scan(void)
{
    snprintf(s_status, sizeof(s_status), "Looking for networks...");
    s_scanning = true;
    if (!panel_wifi_scan_start()) {
        snprintf(s_status, sizeof(s_status), "A scan is already running.");
        s_scanning = false;
        redraw();
        return;
    }
    redraw();
    if (!s_poll) {
        s_poll = lv_timer_create(poll_scan, 250, NULL);
    }
}

/* The radio starts after the LVGL task exists, so the first scan of a boot can
 * be asked for before there is anything to ask. Waiting a moment is cheaper
 * than plumbing a "the radio is up" signal through to a screen that has a Scan
 * button on it anyway. */
static void first_scan(lv_timer_t *t)
{
    lv_timer_delete(t);
    if (s_scr && s_scr == lv_screen_active()) {
        start_scan();
    }
}

/* ---------------------------------------------------------------- page two
 *
 * LVGL, not a document, for the reason in this file's header: LumiLang v1 has no
 * text field and no keyboard. What it does share with a document is its
 * lifetime - built on the way in, and the screen it replaces is deleted, the
 * same two lines lumilang_load() runs. Nothing here survives being left. */

static lv_obj_t *s_pw_scr, *s_ta, *s_msg;

static void pw_gone(lv_event_t *e)
{
    (void) e;
    s_pw_scr = s_ta = s_msg = NULL;
}

/* One tick between saying so and doing it. panel_wifi_provision() restarts the
 * board and does not return, so without the delay the last thing drawn is the
 * keyboard and the panel looks like it crashed on a keypress. */
static void do_join(lv_timer_t *t)
{
    lv_timer_delete(t);
    panel_wifi_provision(s_ssid, s_ta ? lv_textarea_get_text(s_ta) : "");
}

static void on_join(lv_event_t *e)
{
    (void) e;
    if (s_msg) {
        lv_label_set_text(s_msg, "Saving, and restarting into it...");
    }
    lv_timer_create(do_join, 600, NULL);
}

static void on_back(lv_event_t *e)
{
    (void) e;
    ui_wifi_show();                      /* which deletes this screen */
}

static lv_obj_t *pw_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lumilang_token("accent"), 0);
    lv_obj_set_style_text_color(b, lumilang_token("bg"), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static void show_password(const char *ssid)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *scr = lv_obj_create(NULL);
    /* Tokens, through lumilang_token(), rather than a hex literal. This page is
     * not a document, so it cannot be re-themed for free - but it can at
     * least name the same roles as the documents beside it, so a change to
     * the palette moves it too. @req UI-3 */
    lv_obj_set_style_bg_color(scr, lumilang_token("bg"), 0);
    lv_obj_set_style_text_color(scr, lumilang_token("fg"), 0);
    lv_obj_set_style_pad_all(scr, lumilang_screen().safe_inset, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(scr, 6, 0);

    lv_obj_t *who = lv_label_create(scr);
    lv_label_set_text_fmt(who, LV_SYMBOL_WIFI "  %s", ssid);
    lv_obj_set_style_text_color(who, lumilang_token("fg"), 0);

    s_ta = lv_textarea_create(scr);
    lv_obj_set_width(s_ta, LV_PCT(100));
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_password_mode(s_ta, true);
    lv_textarea_set_placeholder_text(s_ta, "password");
    lv_obj_set_style_bg_color(s_ta, lumilang_token("surface_2"), 0);
    lv_obj_set_style_text_color(s_ta, lumilang_token("fg"), 0);

    s_msg = lv_label_create(scr);
    lv_obj_set_style_text_color(s_msg, lumilang_token("muted"), 0);
    lv_label_set_text(s_msg, "");

    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 8, 0);
    pw_button(row, "Join", on_join);
    pw_button(row, "Back", on_back);

    /* The keyboard takes what is left of the page and stays there. Popping it
     * up on focus and away on blur is the usual arrangement and it is the
     * wrong one here: this page exists to be typed into, and a layout that
     * moves while somebody is aiming at a key is worse than a smaller field. */
    lv_obj_t *kb = lv_keyboard_create(scr);
    lv_obj_set_width(kb, LV_PCT(100));
    lv_obj_set_flex_grow(kb, 1);
    lv_keyboard_set_textarea(kb, s_ta);
    /* The tick on a keyboard means "done", and people press it. */
    lv_obj_add_event_cb(kb, on_join, LV_EVENT_READY, NULL);

    lv_obj_add_event_cb(scr, pw_gone, LV_EVENT_DELETE, NULL);
    s_pw_scr = scr;
    lv_screen_load(scr);
    if (old && old != scr) {
        lv_obj_delete(old);              /* one screen alive at a time */
    }
}

/* --------------------------------------------------------------- the verbs */

static void pick(int i)
{
    if (i < 0 || i >= s_aps_n) {
        return;
    }
    strlcpy(s_ssid, s_aps[i].ssid, sizeof(s_ssid));
    if (s_aps[i].open) {
        snprintf(s_status, sizeof(s_status), "Saving, and restarting into it...");
        redraw();
        lv_timer_create(do_join, 600, NULL);
        return;
    }
    show_password(s_aps[i].ssid);
}

bool ui_wifi_event(const char *verb)
{
    if (!verb) {
        return false;
    }
    if (!strcmp(verb, V_SCAN)) {
        start_scan();
        return true;
    }
    if (!strcmp(verb, V_SKIP)) {
        /* A panel with no network is still a panel: it shows what time it has
         * and says it has none. Refusing to leave this screen would make a
         * board whose router is down unusable, which is worse than what this
         * screen is here to fix. */
        ui_lock_show();
        return true;
    }
    if (!strncmp(verb, V_PICK, strlen(V_PICK))) {
        pick(atoi(verb + strlen(V_PICK)));
        return true;
    }
    return false;
}

void ui_wifi_show(void)
{
    /* The first scan of a boot is asked for once, not once per visit: coming
     * back from the passphrase page must not queue a second timer, and a
     * screen that started a scan every time it was shown would spend the
     * radio on a list somebody is already looking at. The Scan button is how
     * a person asks for another one. */
    static bool s_asked;
    draw();
    if (!s_asked) {
        s_asked = true;
        lv_timer_create(first_scan, 1500, NULL);
    }
}
