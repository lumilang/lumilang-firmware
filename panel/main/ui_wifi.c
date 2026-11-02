/* @req PROV-1
 * @req UI-10
 *
 * Joining a network without a second device, from the panel's own glass. Both pages are LumiLang
 * documents, so a keys-only board walks them by focus (UI-100). A scan blocks for seconds, so a
 * timer collects it off the LVGL task. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "esp_err.h"
#include "lumilang.h"
#include "panel.h"

static const char *TAG = "ui.wifi";

#define V_SCAN "sys.wifi.scan"
#define V_SKIP "sys.wifi.skip"
#define V_PICK "sys.wifi.pick."          /* + the index into s_aps */
#define VERB_JOIN "sys.wifi.join"           /* the password field's submit; the text arrives apart from the verb */
#define VERB_BACK "sys.wifi.back"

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
      "\"ap\":{\"background-color\":\"surface-1\",\"border-radius\":\"1.5mm\",\"color\":\"fg\"},"
      /* `on-accent`, not `background-color`: the token the theme *chooses* against the
       * accent, rather than the ground a page is painted on. See the same
       * style in ui_clock.c for what naming `background-color` here measured at. UI-11. */
      "\"go\":{\"background-color\":\"accent\",\"border-radius\":\"1.5mm\",\"color\":\"on-accent\"},"
      "\"alt\":{\"background-color\":\"surface-1\",\"border-radius\":\"1.5mm\",\"color\":\"fg\"}},"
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
       "\"class\":\"sub\",\"width\":\"fill\",\"max-lines\":2},"
      /* 2 mm between rows, which is TOUCH.md rule 3's floor and not a
       * margin: adjacent 7 mm targets one millimetre apart are a list where
       * a mis-aim joins the wrong network, and joining the wrong network is
       * a restart away from being noticed. */
      "{\"type\":\"col\",\"id\":\"wifi_list\",\"width\":\"fill\",\"height\":\"fill\","
       "\"gap\":\"2mm\",\"scroll\":\"y\",\"scroll-snap\":\"child\","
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

/* ---------------------------------------------------------------- page two */

static const char PASSWORD_DOC[] =
    "{\"lumilang\":1,\"id\":\"wifi_pw\","
    "\"classes\":{"
      "\"sub\":{\"font\":\"label\",\"color\":\"muted\"},"
      "\"alt\":{\"background-color\":\"surface-1\",\"border-radius\":\"1.5mm\",\"color\":\"fg\"}},"
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":\"1mm\","
      "\"justify\":\"center\",\"align\":\"center\",\"children\":["
      "{\"type\":\"col\",\"width\":\"fill\",\"when\":{\"round\":{\"width\":\"70%\"}},"
      "\"gap\":\"2mm\",\"children\":["
      "{\"type\":\"label\",\"id\":\"wifi_who\",\"text\":{\"$\":\"ssid\"},\"width\":\"fill\",\"max-lines\":2},"
      "{\"type\":\"input\",\"id\":\"wifi_password\",\"kind\":\"password\","
       "\"placeholder\":\"password\",\"max-length\":63,\"on\":{\"submit\":\"" VERB_JOIN "\"}},"
      "{\"type\":\"label\",\"id\":\"wifi_saving\",\"text\":{\"$\":\"status\"},"
       "\"class\":\"sub\",\"width\":\"fill\",\"max-lines\":2},"
      "{\"type\":\"button\",\"id\":\"wifi_back\",\"width\":\"fill\",\"height\":\"7mm\","
       "\"class\":\"alt\",\"text\":\"Back\",\"on\":{\"tap\":{\"emit\":\"" VERB_BACK "\"}}}]}]}}";

static char s_password[64];

static void show_password(const char *status)
{
    char state[6 * 32 + 80];   /* every byte of the name may escape to six */
    int used = snprintf(state, sizeof(state), "{\"status\":\"%s\",\"ssid\":\"", status);
    lumilang_json_escape(state + used, sizeof(state) - used - 3, s_ssid);
    strlcat(state, "\"}", sizeof(state));
    lumilang_report_t report;
    if (lumilang_load_local(PASSWORD_DOC, state, &report) != ESP_OK) {
        ESP_LOGE(TAG, "the password page did not render - leaving what is on the glass");
    }
}

/* One tick between saying so and doing it: panel_wifi_provision() restarts the board. */
static void do_join(lv_timer_t *t)
{
    lv_timer_delete(t);
    char password[sizeof(s_password)];
    strlcpy(password, s_password, sizeof(password));
    memset(s_password, 0, sizeof(s_password));
    panel_wifi_provision(s_ssid, password);
}

bool ui_wifi_text(const char *verb, const char *password)
{
    if (!verb || strcmp(verb, VERB_JOIN)) {
        return false;
    }
    strlcpy(s_password, password ? password : "", sizeof(s_password));
    show_password("Saving, and restarting into it...");
    lv_timer_create(do_join, 600, NULL);
    return true;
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
    show_password("");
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
    if (!strcmp(verb, VERB_BACK)) {
        ui_wifi_show();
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
    const char *unavailable = panel_wifi_unavailable();   /* @req HW-88 */
    if (unavailable) {
        snprintf(s_status, sizeof(s_status), "%s", unavailable);
    }
    draw();
    if (!s_asked && !unavailable) {
        s_asked = true;
        lv_timer_create(first_scan, 1500, NULL);
    }
}
