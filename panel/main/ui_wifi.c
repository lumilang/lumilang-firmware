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

#include "builtin_doc.h"
#include "esp_err.h"
#include "lumilang.h"
#include "panel.h"

static const char *TAG = "ui.wifi";

#define V_SCAN "sys.wifi.scan"
#define V_SKIP "sys.wifi.skip"
#define VERB_PICK "sys.wifi.pick."          /* + the index into s_access_points */
#define VERB_JOIN "sys.wifi.join"           /* the password field's submit; the text arrives apart from the verb */
#define VERB_BACK "sys.wifi.back"

/* Eight rows. `each`'s `max` is what the budget is counted against - the
 * template once per `max`, because that is what the pool sees - so this is a
 * number with a cost rather than a convenience. Eight rows is sixteen widgets
 * and covers every network a person in a flat can see; PANEL_WIFI_SCAN_MAX is
 * sixteen and the ones past eight are reported in the status line rather than
 * drawn. */
#define WIFI_ROWS 8

/* The state is the scan. Eight rows, each carrying a label and the verb its
 * button emits, both of which are strings from a radio and are escaped rather
 * than trusted. Held only for the render that parses it. */
#define STATE_MAX 2560

static uint64_t s_shown;                 /* lumilang_doc_id() of the picker's last render */
static lv_timer_t *s_poll;
static bool s_scanning;
static char s_status[96] = "Looking for networks...";

/* The rows drawn, kept where a verb handler can reach it. A row's verb carries
 * only an index: the label has decorations on it, and the SSID has to reach NVS
 * exactly as the radio reported it. s_access_point_count counts every network the scan found. */
static panel_wifi_ap_t s_access_points[WIFI_ROWS];
static int             s_access_point_count;
static char            s_ssid[33];

/* ---------------------------------------------------------------- page one */

/* The picker is the document on the glass. */
static bool picker_up(void)
{
    return s_shown && s_shown == lumilang_doc_id();
}

static void build_state(char *out)
{
    char esc[224];
    lumilang_json_escape(esc, sizeof(esc), s_status);
    int n = snprintf(out, STATE_MAX, "{\"status\":\"%s\",\"aps\":[", esc);

    int rows = s_access_point_count < WIFI_ROWS ? s_access_point_count : WIFI_ROWS;
    for (int i = 0; i < rows && n > 0 && n < STATE_MAX; i++) {
        char label[56];
        /* Signal as three states, not as a number. -67 dBm means nothing to
         * the person holding the panel; "weak" tells them to try the other
         * one. */
        const char *bar = s_access_points[i].rssi > -60 ? ""
                        : (s_access_points[i].rssi > -75 ? "  (fair)" : "  (weak)");
        /* The precision is not decoration. An SSID is 32 bytes plus a
         * terminator the radio is trusted to have written, and %s on a buffer
         * whose termination the compiler cannot see is an unbounded read as
         * far as it is concerned - which is what -Werror=format-truncation
         * says when this is built for size. */
        snprintf(label, sizeof(label), "%s  %.32s%s%s", LV_SYMBOL_WIFI,
                 s_access_points[i].ssid, s_access_points[i].open ? "  (open)" : "", bar);
        lumilang_json_escape(esc, sizeof(esc), label);
        n += snprintf(out + n, STATE_MAX - n,
                      "%s{\"label\":\"%s\",\"verb\":\"" VERB_PICK "%d\"}",
                      i ? "," : "", esc, i);
    }
    if (n > 0 && n < STATE_MAX) {
        snprintf(out + n, STATE_MAX - n, "],\"scanning\":%d}",
                 s_scanning ? 1 : 0);
    }
}

static void draw(void)
{
    char *doc = builtin_doc("wifi"), *state = malloc(STATE_MAX);
    if (!doc || !state) {
        ESP_LOGE(TAG, "no room to draw the network picker - leaving what is on the glass");
        free(doc);
        free(state);
        return;
    }
    build_state(state);
    lumilang_report_t rep;
    esp_err_t err = lumilang_load_local(doc, state, &rep);
    free(state);
    free(doc);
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
    /* @lv-obj-del GS3 draw.arm: lv_obj_add_event_cb -> lumilang_doc_id */
    s_shown = lumilang_doc_id();
}

static void redraw(void)
{
    if (!picker_up()) {
        return;                    /* somebody else has the glass */
    }
    draw();
}

/* ----------------------------------------------------------------- the scan */

static void take_scan(void)
{
    panel_wifi_ap_t *found = malloc(PANEL_WIFI_SCAN_MAX * sizeof(*found));   /* strongest first: the rows keep the head */
    s_access_point_count = found ? panel_wifi_scan_result(found, PANEL_WIFI_SCAN_MAX) : 0;
    if (s_access_point_count) {
        memcpy(s_access_points, found, (s_access_point_count < WIFI_ROWS ? s_access_point_count : WIFI_ROWS) * sizeof(*found));
    }
    free(found);
    s_scanning = false;
    if (s_access_point_count == 0) {
        snprintf(s_status, sizeof(s_status),
                 "Nothing answered. The radio may still be starting - press "
                 "Scan again.");
    } else if (s_access_point_count > WIFI_ROWS) {
        snprintf(s_status, sizeof(s_status),
                 "%d networks, strongest %d shown. Touch one.", s_access_point_count,
                 WIFI_ROWS);
    } else {
        snprintf(s_status, sizeof(s_status), "%d network%s. Touch one.",
                 s_access_point_count, s_access_point_count == 1 ? "" : "s");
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
    if (picker_up()) {
        start_scan();
    }
}

/* ---------------------------------------------------------------- page two */

static char s_password[64];

static void show_password(const char *status)
{
    char state[6 * 32 + 80];   /* every byte of the name may escape to six */
    int used = snprintf(state, sizeof(state), "{\"status\":\"%s\",\"ssid\":\"", status);
    lumilang_json_escape(state + used, sizeof(state) - used - 3, s_ssid);
    strlcat(state, "\"}", sizeof(state));
    char *doc = builtin_doc("wifi_password");
    lumilang_report_t report;
    if (!doc || lumilang_load_local(doc, state, &report) != ESP_OK) {
        ESP_LOGE(TAG, "the password page did not render - leaving what is on the glass");
    }
    free(doc);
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
    if (i < 0 || i >= s_access_point_count || i >= WIFI_ROWS) {
        return;
    }
    strlcpy(s_ssid, s_access_points[i].ssid, sizeof(s_ssid));
    if (s_access_points[i].open) {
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
        ui_settings_took_back();
        ui_lock_show();
        return true;
    }
    if (!strcmp(verb, VERB_BACK)) {
        ui_wifi_show();
        return true;
    }
    if (!strncmp(verb, VERB_PICK, strlen(VERB_PICK))) {
        pick(atoi(verb + strlen(VERB_PICK)));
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
    ui_settings_hand_off();   /* no app's view covers it till the person leaves @req SEC-32 */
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
