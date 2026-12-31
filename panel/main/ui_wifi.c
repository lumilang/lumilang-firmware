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
#define VERB_PICK "sys.wifi.pick."          /* + the index into s_rows */
#define VERB_OTHER "sys.wifi.other"         /* a network that hides its name */
#define VERB_NAME "sys.wifi.name"           /* the name field's submit; the text arrives apart from the verb */
#define VERB_JOIN "sys.wifi.join"           /* the password field's submit; the text arrives apart from the verb */
#define VERB_BACK "sys.wifi.back"

/* The list's `limit` in picker.lumi.json, which screenpack takes from here; the
 * list builds only the rows in view, so the pool pays for the viewport. The
 * last row is Other network. @req PROV-3 */
#define WIFI_ROWS 64
#define NETWORK_ROWS (WIFI_ROWS - 1)
#define ASK_EMPTY_IF_OPEN "Leave it empty if it is open."

static uint64_t s_shown;                 /* lumilang_doc_id() of the picker's last render */
static lv_timer_t *s_poll;
static bool s_scanning;
static char s_status[96] = "Looking for networks...";

/* The scan's rows, heap held while the picker may pick one. A row's verb
 * carries only an index: the label has decorations on it, and the SSID has to
 * reach NVS exactly as the radio reported it. */
static panel_wifi_ap_t *s_rows;
static int              s_row_count;
static char             s_ssid[33];

/* ---------------------------------------------------------------- page one */

/* The picker is the document on the glass. */
static bool picker_up(void)
{
    return s_shown && s_shown == lumilang_doc_id();
}

static int listed_rows(void)
{
    return s_row_count < NETWORK_ROWS ? s_row_count : NETWORK_ROWS;
}

/* One row of the state, or its length when `out` is NULL. */
static int row_json(char *out, size_t room, int index)
{
    char label[72], escaped[72 + 5 * 32], verb[sizeof(VERB_PICK) + 3];   /* only the name's 32 bytes may escape, to six each */
    if (index == listed_rows()) {
        snprintf(label, sizeof(label), "Other network...");
        snprintf(verb, sizeof(verb), VERB_OTHER);
    } else {
        /* Signal as three states, not as a number: "weak" tells a person to try the other one. */
        const panel_wifi_ap_t *row = &s_rows[index];
        const char *bar = row->rssi > -60 ? "" : (row->rssi > -75 ? "  (fair)" : "  (weak)");
        const char *security = row->security_differs ? "  (some open)" : (row->open ? "  (open)" : "");
        /* %.32s: the compiler cannot see the radio's terminator, and -Werror=format-truncation reads %s as unbounded. */
        snprintf(label, sizeof(label), "%s  %.32s%s%s", LV_SYMBOL_WIFI, row->ssid, security, bar);
        snprintf(verb, sizeof(verb), VERB_PICK "%d", index);
    }
    lumilang_json_escape(escaped, sizeof(escaped), label);
    return snprintf(out, room, "%s{\"label\":\"%s\",\"verb\":\"%s\"}", index ? "," : "", escaped, verb);
}

/* picker.lumi.json, which the server join shares, takes its buttons' verbs and words from the state. */
#define PICKER_HEAD "{\"go_verb\":\"" V_SCAN "\",\"skip_verb\":\"" V_SKIP "\",\"skip\":\"Not now\",\"typing\":0,\"status\":\"%s\",\"rows\":["
#define PICKER_SCAN "\\uf021  Scan"

/* The state is the scan, sized from the rows it lists; NULL when the heap has no room for it. */
static char *state_new(void)
{
    char escaped[6 * sizeof(s_status)];
    lumilang_json_escape(escaped, sizeof(escaped), s_status);
    size_t size = strlen(escaped) + sizeof(PICKER_HEAD "],\"go\":\"" PICKER_SCAN "\"}");
    for (int index = 0; index <= listed_rows(); index++) {
        size += (size_t) row_json(NULL, 0, index);
    }
    char *state = malloc(size);
    if (!state) {
        return NULL;
    }
    int used = snprintf(state, size, PICKER_HEAD, escaped);
    for (int index = 0; index <= listed_rows(); index++) {
        used += row_json(state + used, size - (size_t) used, index);
    }
    snprintf(state + used, size - (size_t) used, s_scanning ? "]}" : "],\"go\":\"" PICKER_SCAN "\"}");   /* no Scan while one runs */
    return state;
}

static void draw(void)
{
    char *doc = builtin_doc("picker"), *state = state_new();
    if (!doc || !state) {
        ESP_LOGE(TAG, "no room to draw the network picker - leaving what is on the glass");
        free(doc);
        free(state);
        return;
    }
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
    free(s_rows);
    s_row_count = panel_wifi_scan_take(&s_rows);
    s_scanning = false;
    if (s_row_count == 0) {
        snprintf(s_status, sizeof(s_status),
                 "Nothing answered. The radio may still be starting - press "
                 "Scan again.");
    } else if (s_row_count > NETWORK_ROWS) {
        ESP_LOGW(TAG, "%d networks, %d listed", s_row_count, NETWORK_ROWS);
        snprintf(s_status, sizeof(s_status), "The strongest %d of %d are listed.", NETWORK_ROWS, s_row_count);
    } else {
        snprintf(s_status, sizeof(s_status), "%d network%s. Touch one.",
                 s_row_count, s_row_count == 1 ? "" : "s");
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

/* The network a person confirmed, taken whole at that press: no later word changes it (SEC-63). While it waits to be joined every
 * Wi-Fi step is ignored. */
static void do_join(lv_timer_t *t);
static struct { bool pending; char ssid[33]; char password[64]; } s_confirmed;

static void confirmed_join(const char *ssid, const char *password)
{
    strlcpy(s_confirmed.ssid, ssid, sizeof s_confirmed.ssid);
    strlcpy(s_confirmed.password, password, sizeof s_confirmed.password);
    s_confirmed.pending = true;
    lv_timer_create(do_join, 600, NULL);
}

/* The password page; `naming` swaps its field for the name of a network that hides it. */
static void show_password(const char *status, bool naming)
{
    char state[6 * 32 + 80];   /* every byte of the name may escape to six */
    int used = snprintf(state, sizeof(state), "{\"naming\":%d,\"status\":\"%s\",\"ssid\":\"", naming, status);
    lumilang_json_escape(state + used, sizeof(state) - used - 3, naming ? "" : s_ssid);
    strlcat(state, "\"}", sizeof(state));
    char *doc = builtin_doc("wifi_password");
    lumilang_report_t report;
    if (!doc || lumilang_load_local(doc, state, &report) != ESP_OK) {
        ESP_LOGE(TAG, "the password page did not render - leaving what is on the glass");
    }
    free(doc);
}

/* One tick between saying so and doing it: panel_wifi_provision() restarts the board, unless it could not save. */
static void do_join(lv_timer_t *t)
{
    lv_timer_delete(t);
    __typeof__(s_confirmed) taken = s_confirmed;
    memset(&s_confirmed, 0, sizeof s_confirmed);
    if (panel_wifi_provision(taken.ssid, taken.password) != ESP_OK) {
        show_password("The panel could not save it. Try again.", false);
    }
}

/* Any verb of this screen: the first letters every one of them has. */
static bool wifi_step(const char *verb)
{
    return verb && !strncmp(verb, VERB_PICK, strlen("sys.wifi") + 1);
}

bool ui_wifi_text(const char *verb, const char *text)
{
    if (s_confirmed.pending) {
        return wifi_step(verb);
    }
    if (verb && !strcmp(verb, VERB_NAME)) {
        size_t length = strlen(text ? text : "");
        if (length == 0 || length >= sizeof(s_ssid)) {
            show_password(length ? "It has at most 32 bytes." : "Type its name.", true);
            return true;
        }
        strlcpy(s_ssid, text, sizeof(s_ssid));
        show_password(ASK_EMPTY_IF_OPEN, false);
        return true;
    }
    if (!verb || strcmp(verb, VERB_JOIN)) {
        return false;
    }
    confirmed_join(s_ssid, text ? text : "");
    show_password("Saving, and restarting into it...", false);
    return true;
}

/* --------------------------------------------------------------- the verbs */

static void pick(int index)
{
    if (index < 0 || index >= listed_rows()) {
        return;
    }
    strlcpy(s_ssid, s_rows[index].ssid, sizeof(s_ssid));
    if (s_rows[index].open) {
        snprintf(s_status, sizeof(s_status), "Saving, and restarting into it...");
        redraw();
        confirmed_join(s_rows[index].ssid, "");
        return;
    }
    show_password(s_rows[index].security_differs ? ASK_EMPTY_IF_OPEN : "", false);
}

bool ui_wifi_event(const char *verb)
{
    if (!verb || s_confirmed.pending) {
        return wifi_step(verb);
    }
    if (!strcmp(verb, V_SCAN)) {
        start_scan();
        return true;
    }
    if (!strcmp(verb, V_SKIP)) {
        /* Not now must always leave: a board whose router is down stays usable. @req UI-213 */
        free(s_rows);
        s_rows = NULL;
        s_row_count = 0;
        ui_settings_took_back();
        panel_home();
        return true;
    }
    if (!strcmp(verb, VERB_OTHER)) {
        show_password("Type its name.", true);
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
