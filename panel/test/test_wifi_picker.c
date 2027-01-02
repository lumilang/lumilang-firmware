/* @req PROV-3 @req PROV-2 @req UI-212. ui_wifi.c over panel_wifi.c's real scan, lumilang faked: every network heard is a pickable row
 * and its name and password reach NVS exactly; the server join's screens in both languages and Forget server asks first
 * (ui_server.c, mqtt-link faked). "FAIL" and exit 1 on a miss; `--state COUNT FILE` writes a state for the renderer,
 * `--join DIR` every state of the join.
 * Run by panel/test/test_wifi_picker.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hostplug.h"
#include "esp_log.h"
#include "lumilang.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "panel.h"
#include "platform.h"
#include "plug.h"
#include "server_join.h"

#define LISTED_MAX 63   /* ui_wifi.c's NETWORK_ROWS: the list's 64 rows less Other network */

static int s_failures, s_restarts;
static char s_document[32], s_state[65536];
static uint64_t s_document_id;
static int s_loads;

#define CHECK(condition, what, of) do { if (!(condition)) { printf("  FAIL  %s: %s\n", of, what); s_failures++; } } while (0)

void panel_restart_planned(void) { s_restarts++; }

/* ---- lumilang, the screens and LVGL's timers, faked ------------------------------------------------------------- */

const char *builtin_document(const char *name) { return name; }

lumilang_err_t lumilang_load_local(const char *doc_json, const char *state_json, lumilang_report_t *report)
{
    memset(report, 0, sizeof(*report));
    static uint64_t loaded;
    /* As lumilang does: the document already up is patched in place and keeps its id. */
    if (!s_document_id || s_document_id != loaded || strcmp(s_document, doc_json)) s_document_id++;
    loaded = s_document_id;
    s_loads++;
    snprintf(s_document, sizeof(s_document), "%s", doc_json);
    snprintf(s_state, sizeof(s_state), "%s", state_json ? state_json : "");
    return LUMILANG_OK;
}

uint64_t lumilang_doc_id(void) { return s_document_id; }

/* JSON's escapes, enough for the state to parse; the renderer pass reads it with the real lumilang. */
size_t lumilang_json_escape(char *out, size_t room, const char *in)
{
    size_t at = 0;
    const unsigned char *byte = (const unsigned char *) in;
    for (; *byte && at + 7 < room; byte++) {
        if (*byte == '"' || *byte == '\\' || *byte < 0x20) {
            at += (size_t) snprintf(out + at, room - at, *byte < 0x20 ? "\\u%04x" : "\\%c", *byte);
        } else {
            out[at++] = (char) *byte;
        }
    }
    out[at] = '\0';
    return (size_t) (byte - (const unsigned char *) in);
}

void ui_settings_hand_off(void) {}
static int s_locks;
void ui_settings_took_back(void) {}
void panel_home(void) { s_locks++; }
bool lumilang_unloaded(void) { return false; }
bool panel_updating(void) { return true; }

typedef struct {
    lv_timer_cb_t callback;
    bool live;
} timer_slot_t;
static timer_slot_t s_timers[16];

lv_timer_t *lv_timer_create(lv_timer_cb_t callback, uint32_t period, void *user_data)
{
    (void) period;
    (void) user_data;
    for (size_t slot = 0; slot < sizeof(s_timers) / sizeof(s_timers[0]); slot++) {
        if (!s_timers[slot].live) {
            s_timers[slot] = (timer_slot_t) {callback, true};
            return (lv_timer_t *) &s_timers[slot];
        }
    }
    printf("  FAIL  more than 16 timers\n");
    exit(1);
}

void lv_timer_delete(lv_timer_t *timer) { ((timer_slot_t *) timer)->live = false; }

/* Every live timer once, the scan task its turn and the UI loop's passes, until nothing is left to run. */
static void settle(void)
{
    host_clock_advance_us(10 * 1000000);
    ui_server_service();
    for (int round = 0; round < 200; round++) {
        host_task_pump();
        bool ran = false;
        for (size_t slot = 0; slot < sizeof(s_timers) / sizeof(s_timers[0]); slot++) {
            if (s_timers[slot].live) {
                s_timers[slot].callback((lv_timer_t *) &s_timers[slot]);
                ran = true;
            }
        }
        if (!ran && !panel_wifi_scan_busy()) {
            return;
        }
    }
}

/* ---- the server join, and Forget server (ui_server.c, PROV-2, SEC-36) ------------------------ */

static bool s_join_open, s_forgettable;
static int s_forgets, s_esp_restarts;

bool cap_mqtt_join_open(void) { return s_join_open; }
static cap_mqtt_join_t s_join;
static char s_step[32];
static void (*s_join_changed)(void);
static const char *s_language = "en";

const char *plug_language(void) { return s_language; }
bool cap_mqtt_join_read(cap_mqtt_join_t *join) { *join = s_join; return s_join_open; }
bool cap_mqtt_join_step(const char *step, const char *text)
{
    (void) text;
    snprintf(s_step, sizeof(s_step), "%s", step);
    return true;
}
void cap_mqtt_join_watch(void (*changed)(void)) { s_join_changed = changed; }
static bool s_epd;
bool panel_display_is_epd(void) { return s_epd; }
/* The join screen is loaded as the firmware's own document, which lumilang lets no host patch. @req SEC-20 */
lumilang_err_t lumilang_patch(const char *state_json, lumilang_report_t *report)
{
    (void) state_json;
    memset(report, 0, sizeof(*report));
    return LUMILANG_ERR_INVALID_STATE;
}
bool cap_mqtt_forgettable(void) { return s_forgettable; }
static const char *s_own_server;       /* the own MQTT server kept */
static char s_own_kept[160];           /* what was kept, `address|user|password` */
static bool s_own_ask;
const char *cap_mqtt_own(void) { return s_own_server; }
bool cap_mqtt_own_asked(void) { bool asked = s_own_ask; s_own_ask = false; return asked; }
bool cap_mqtt_own_address(const char *typed, char address[CAP_MQTT_ADDRESS_MAX])
{
    if (!strchr(typed, '.')) return false;
    snprintf(address, CAP_MQTT_ADDRESS_MAX, "%s%s", strstr(typed, "://") ? "" : "mqtt://", typed);
    return true;
}
static bool s_own_refuses;
bool cap_mqtt_own_keep(const char *address, const char *user, const char *password)
{
    if (!s_own_refuses) snprintf(s_own_kept, sizeof s_own_kept, "%s|%s|%s", address, user, password);
    return false;   /* kept, the panel would restart */
}
bool cap_mqtt_forget(void) { s_forgets++; return true; }
void esp_restart(void) { s_esp_restarts++; }
void ui_settings_show(void) {}
void ui_settings_hide(void) {}

/* The app the panel runs: what the server sent while pairing held the glass is drawn when it is asked to refresh. */
static int s_app_redraws;
static const plug_entry_t s_app;
const plug_entry_t *plug_active(void) { return &s_app; }
void plug_refresh(const char *state_json) { (void) state_json; s_app_redraws++; }
static bool s_app_at_home = true;
bool plug_at_home(void) { return s_app_at_home; }

/* ---- the radio ------------------------------------------------------------------------------------------------ */

/* Network `rank` (0 strongest) of a scan: heard out of order, so the picker's order is its own. */
static void network_name(char *out, size_t room, int rank) { snprintf(out, room, "Flat %02d", rank + 1); }

static void radio_hears(int count)
{
    for (int heard = 0; heard < count; heard++) {
        int rank = (heard * 37 + 11) % count;
        char name[33];
        network_name(name, sizeof(name), rank);
        fake_wifi_add_ap(name, (int8_t) (-20 - rank), false);
    }
}

static void scan(void)
{
    ui_wifi_show();
    ui_wifi_event("sys.wifi.scan");
    settle();
}

static void radio_reset(void)
{
    fake_wifi_reset();
    fake_nvs_reset();
    nvs_flash_init();
    fake_httpd_reset();
    panel_wifi_start(NULL);
}

static int occurrences(const char *text, const char *word)
{
    int count = 0;
    for (const char *at = strstr(text, word); at; at = strstr(at + 1, word)) count++;
    return count;
}

/* Picks row `row` of the picker; a secured row is joined with `password`. True when the name `ssid` reached NVS. */
static bool joins(int row, const char *ssid, const char *password, const char *of)
{
    char verb[32];
    snprintf(verb, sizeof(verb), "sys.wifi.pick.%d", row);
    int restarts = s_restarts;
    ui_wifi_event(verb);
    if (!strcmp(s_document, "wifi_password")) {
        ui_wifi_text("sys.wifi.join", password);
    }
    settle();
    const char *got_ssid = fake_nvs_get_str("wifi", "ssid"), *got_password = fake_nvs_get_str("wifi", "pass");
    CHECK(s_restarts == restarts + 1, "the panel did not restart into it", of);
    return got_ssid && got_password && !strcmp(got_ssid, ssid) && !strcmp(got_password, password);
}

/* A network that could not be saved: the password page says so and takes it again, with no restart. */
static void an_unsaved_network(void)
{
    const char *of = "a store that takes no write";
    radio_reset();
    radio_hears(3);
    scan();
    int restarts = s_restarts;
    fake_nvs_refuse_writes(1);
    ui_wifi_event("sys.wifi.pick.0");
    ui_wifi_text("sys.wifi.join", "correcthorse");
    settle();
    fake_nvs_refuse_writes(0);
    CHECK(s_restarts == restarts, "the panel restarted", of);
    CHECK(!strcmp(s_document, "wifi_password") && strstr(s_state, "could not save"), "the screen does not say so", of);
    ui_wifi_text("sys.wifi.join", "correcthorse");
    settle();
    CHECK(s_restarts == restarts + 1, "a second try is not taken", of);
}

static void every_row_picks(int count)
{
    char of[64], name[33];
    snprintf(of, sizeof(of), "%d networks", count);
    radio_reset();
    radio_hears(count);
    scan();
    int listed = count < LISTED_MAX ? count : LISTED_MAX;
    CHECK(!strcmp(s_document, "picker"), "the picker is not up", of);
    CHECK(occurrences(s_state, "\"verb\":\"sys.wifi.pick.") == listed, "not every network is a row", of);
    CHECK(occurrences(s_state, "\"verb\":\"sys.wifi.other\"}]") == 1, "Other network is not the last row", of);
    for (int rank = 1; rank < listed; rank++) {
        char previous[33];
        network_name(previous, sizeof(previous), rank - 1);
        network_name(name, sizeof(name), rank);
        const char *before = strstr(s_state, previous), *after = strstr(s_state, name);
        CHECK(before && after && before < after, "the rows are not strongest first", of);
    }
    if (count > LISTED_MAX) {
        char said[64];
        snprintf(said, sizeof(said), "The strongest %d of %d are listed.", LISTED_MAX, count);
        CHECK(strstr(s_state, said), "the status does not say how many are not listed", of);
    }
    int rows[] = {0, 8, listed - 1};
    for (size_t pick = 0; pick < sizeof(rows) / sizeof(rows[0]); pick++) {
        if (rows[pick] >= listed) continue;
        char what[96];
        network_name(name, sizeof(name), rows[pick]);
        snprintf(what, sizeof(what), "%s, row %d", of, rows[pick] + 1);
        CHECK(joins(rows[pick], name, "correct horse", what), "picking the row stored another network", what);
        ui_wifi_event("sys.wifi.back");
    }
}

/* One name from three access points: one row, the strongest signal, and a password asked because one is secured. */
static void one_row_per_name(void)
{
    const char *of = "one name from three access points";
    radio_reset();
    fake_wifi_add_ap("Cellar", -80, false);
    fake_wifi_add_ap("Shared", -82, false);
    fake_wifi_add_ap("Shared", -45, true);
    fake_wifi_add_ap("Shared", -70, false);
    scan();
    CHECK(occurrences(s_state, "Shared") == 1, "the name is not one row", of);
    CHECK(strstr(s_state, "Shared  (some open)\"") != NULL, "the row does not say its security differs", of);
    CHECK(strstr(s_state, "Shared") < strstr(s_state, "Cellar"), "the row is not placed by its strongest signal", of);
    ui_wifi_event("sys.wifi.pick.0");
    CHECK(!strcmp(s_document, "wifi_password"), "no password is asked for", of);
    CHECK(joins(0, "Shared", "", of), "an empty password did not store the name", of);
}

/* Names the radio reports with bytes JSON escapes, and of 32 bytes, reach NVS as they were heard. */
static void names_arrive_whole(void)
{
    static const char *const names[] = {
        "Home \"Net\" \\ 5G", "0123456789abcdef0123456789abcdef", "tab\there", "Caf\xc3\xa9 {}[],:",
    };
    radio_reset();
    for (size_t index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
        fake_wifi_add_ap(names[index], (int8_t) (-40 - (int) index), false);
    }
    scan();
    for (size_t index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
        CHECK(joins((int) index, names[index], "pw", names[index]), "the name reached NVS changed", "a name with JSON's bytes");
        ui_wifi_event("sys.wifi.back");
    }
}

/* Other network: the password page asks for a name, then the password; an empty or too long name is asked again. */
static void a_hidden_network(void)
{
    const char *of = "Other network";
    radio_reset();
    fake_wifi_add_ap("Visible", -50, false);
    scan();
    CHECK(ui_wifi_event("sys.wifi.other") && strstr(s_state, "\"naming\":1"), "no name asked for", of);
    ui_wifi_text("sys.wifi.name", "");
    CHECK(strstr(s_state, "\"naming\":1"), "an empty name was taken", of);
    ui_wifi_text("sys.wifi.name", "0123456789abcdef0123456789abcdefX");
    CHECK(strstr(s_state, "\"naming\":1") && strstr(s_state, "32 bytes"), "a 33-byte name was taken", of);
    ui_wifi_text("sys.wifi.name", "Hidden Lab");
    CHECK(strstr(s_state, "\"naming\":0") && strstr(s_state, "\"ssid\":\"Hidden Lab\""), "no password asked for the name", of);
    ui_wifi_text("sys.wifi.join", "secret");
    settle();
    const char *got_ssid = fake_nvs_get_str("wifi", "ssid"), *got_password = fake_nvs_get_str("wifi", "pass");
    CHECK(got_ssid && !strcmp(got_ssid, "Hidden Lab"), "the typed name was not stored", of);
    CHECK(got_password && !strcmp(got_password, "secret"), "the password was not stored", of);
}

/* @req SEC-63. What a person confirmed is what is joined: the name and the password are taken at the press, and no Wi-Fi step
 * is taken between that press and the join. */
static void the_confirmed_network_is_the_one_joined(void)
{
    const char *of = "a name changed after the press";
    radio_reset();
    fake_wifi_add_ap("Open Cafe", -40, true);
    scan();
    ui_wifi_event("sys.wifi.other");
    ui_wifi_text("sys.wifi.name", "Home Net");
    ui_wifi_text("sys.wifi.join", "secret");
    ui_wifi_text("sys.wifi.name", "Other Net");   /* arrives before the join runs */
    ui_wifi_event("sys.wifi.other");
    ui_wifi_event("sys.wifi.back");
    settle();
    const char *got_ssid = fake_nvs_get_str("wifi", "ssid"), *got_password = fake_nvs_get_str("wifi", "pass");
    CHECK(got_ssid && !strcmp(got_ssid, "Home Net"), "the join took a name set after the press", of);
    CHECK(got_password && !strcmp(got_password, "secret"), "or lost the password", of);

    of = "an open network picked, a name set after the press";
    radio_reset();
    fake_wifi_add_ap("Open Cafe", -40, true);
    scan();
    ui_wifi_event("sys.wifi.pick.0");
    ui_wifi_text("sys.wifi.name", "Other Net");
    ui_wifi_event("sys.wifi.pick.1");
    settle();
    got_ssid = fake_nvs_get_str("wifi", "ssid");
    CHECK(got_ssid && !strcmp(got_ssid, "Open Cafe"), "the join took a network other than the one picked", of);
}

/* A phase the capability may be in, with what goes with it. */
static const struct {
    const char *name;
    cap_mqtt_join_t join;
} JOINS[] = {
    {"01-looking", {CAP_MQTT_JOIN_LOOKING, "", "", 0, false}},
    {"02-connecting", {CAP_MQTT_JOIN_CONNECTING, "Home", "", 0, false}},
    {"03-code", {CAP_MQTT_JOIN_CODE, "Home", "026805", 581, false}},
    {"04-wrong-code", {CAP_MQTT_JOIN_WRONG_CODE, "Home", "026805", 581, false}},
    {"05-new-code", {CAP_MQTT_JOIN_NEW_CODE, "Home", "718042", 581, false}},
    {"06-paired", {CAP_MQTT_JOIN_JOINED, "Home", "", 0, false}},
    {"07-contact-lost", {CAP_MQTT_JOIN_LOST, "", "", 0, false}},
    {"08-expired", {CAP_MQTT_JOIN_EXPIRED, "Home", "", 0, false}},
    {"09-not-finished", {CAP_MQTT_JOIN_REFUSED, "Home", "", 0, false}},
    {"10-nothing-found", {CAP_MQTT_JOIN_NOTHING, "", "", 0, false}},
    {"11-no-answer", {CAP_MQTT_JOIN_UNREACHABLE, "Home", "", 0, false}},
    {"12-outdated", {CAP_MQTT_JOIN_OUTDATED, "Home", "", 0, false}},
    {"13-by-hand", {CAP_MQTT_JOIN_TYPING, "", "", 0, false}},
    {"14-no-address", {CAP_MQTT_JOIN_MISTYPED, "", "", 0, false}},
    {"16-no-wifi", {CAP_MQTT_JOIN_NO_NETWORK, "", "", 0, false}},
};
#define JOIN_COUNT (sizeof(JOINS) / sizeof(JOINS[0]))

static void join_shows(size_t index)
{
    s_document_id++;   /* another screen was up: this one is drawn */
    s_join = JOINS[index].join;
    s_join_open = true;   /* opened while it pairs; mqtt-link closes a join that is done */
    ui_server_verb("sys.server", NULL);
}

/* The value of `"key":"..."` in the state, or "". */
static const char *member(const char *key, char *out, size_t room)
{
    char lead[32];
    snprintf(lead, sizeof(lead), "\"%s\":\"", key);
    const char *start = strstr(s_state, lead);
    snprintf(out, room, "%.*s", start ? (int) strcspn(start + strlen(lead), "\"") : 0, start ? start + strlen(lead) : "");
    return out;
}

/* Every phase says its own title in both languages and has a tap that leads on. */
static void every_phase_has_its_screen(void)
{
    char titles[JOIN_COUNT * 2][64];
    for (size_t index = 0; index < JOIN_COUNT * 2; index++) {
        const char *of = JOINS[index / 2].name;
        char go[48], skip[48];
        s_language = index % 2 ? "de-AT" : "en";
        join_shows(index / 2);
        member("title", titles[index], sizeof(titles[index]));
        CHECK(titles[index][0] != '\0', "the screen has no title", of);
        for (size_t earlier = 0; earlier < index; earlier++) {
            CHECK(strcmp(titles[earlier], titles[index]), "another phase, or the other language, says the same title", of);
        }
        CHECK(member("go_verb", go, sizeof(go))[0] || member("skip_verb", skip, sizeof(skip))[0], "nothing leads on", of);
        CHECK(!strcmp(s_document, "pair"), "the wrong document is up", of);
        CHECK(strstr(s_state, "%s") == NULL, "a name is missing from its sentence", of);
        char text[160];
        CHECK(JOINS[index / 2].join.code[0] || member("text", text, sizeof(text))[0], "the screen has no sentence", of);
        CHECK(strstr(s_state, "\"beat\":"), "the light has no place to stand", of);
    }
    s_language = "fr";
    join_shows(0);
    CHECK(JOIN_COUNT == CAP_MQTT_JOIN_PHASES, "a phase is not looked at", "every phase");
    CHECK(strstr(s_state, "Looking for Home Assistant"), "a language without words is not English", "French");
    s_language = "en";
}

/* Opening the screen only looks, every tap is passed on, and the screen is drawn again only when it changed. */
static void server_join(void)
{
    const char *of = "server join";
    static const char *const STEPS[][2] = {{"sys.server.hand", "hand"}, {"sys.server.back", "back"}, {"sys.server.again", "again"},
                                           {"sys.server.type", "type"}};
    join_shows(0);
    CHECK(!strcmp(s_step, "look"), "opening the screen does more than look", of);
    for (size_t index = 0; index < sizeof(STEPS) / sizeof(STEPS[0]); index++) {
        CHECK(ui_server_verb(STEPS[index][0], "ha.local") && !strcmp(s_step, STEPS[index][1]), "a tap is not passed on", STEPS[index][0]);
    }
    join_shows(6);
    CHECK(strstr(s_state, "Is Home Assistant running?"), "with several servers, none of them is named", of);
    join_shows(2);
    CHECK(strstr(s_state, "\"code\":26805,"), "the code is no JSON number", of);
    CHECK(strstr(s_state, "open Displays, then Panels"), "the code screen does not name Home Assistant's menu", of);
    s_language = "de";
    join_shows(2);
    CHECK(strstr(s_state, "Displays, dann Panels"), "the German code screen does not name Home Assistant's menu", of);
    s_language = "en";
    join_shows(2);
    int before = s_loads;
    s_join_changed();
    CHECK(s_loads == before, "a change that shows nothing new draws again, over a half-typed address", of);
    s_join.phase = CAP_MQTT_JOIN_NEW_CODE;
    s_join_changed();
    CHECK(s_loads == before + 1, "a new code is not drawn", of);
    s_join_open = false;
    CHECK(!ui_server_available(), "a panel with a server offers the join", of);
}

void host_clock_advance_us(int64_t us);

/* The code's validity counts down by the panel's own clock, without drawing the screen again; e-paper gets one line. */
static void code_counts_down(void)
{
    const char *of = "the code's validity";
    join_shows(2);
    CHECK(strstr(s_state, "\"valid\":\"Valid for 9:41 min\"") && strstr(s_state, "\"help1\""), "no time left or no help", of);
    uint64_t document = s_document_id;
    int loads = s_loads;
    ui_server_service();
    CHECK(s_loads == loads, "a second that has not passed is written", of);
    s_join.seconds_left = 59;
    host_clock_advance_us(1000000);
    ui_server_service();
    s_join_changed();
    CHECK(s_loads == loads + 1 && strstr(s_state, "\"valid\":\"Valid for 0:59 min\",\"left\":9,") && s_document_id == document,
          "the countdown stands, redraws the screen or says the wrong time", of);
    s_join.seconds_left = 57;
    host_clock_advance_us(600000);
    s_join_changed();   /* news that shows nothing must not put the next second off */
    host_clock_advance_us(600000);
    ui_server_service();
    CHECK(strstr(s_state, "Valid for 0:57 min"), "the join's news holds the countdown up", of);
    join_shows(3);   /* the wrong code's screen, where the light stands */
    s_join.seconds_left = 58;
    loads = s_loads;
    host_clock_advance_us(1000000);
    ui_server_service();
    CHECK(s_loads == loads + 1 && strstr(s_state, "Valid for 0:58 min"), "the countdown stands after a wrong code", of);
    s_epd = true;
    join_shows(2);
    s_join.seconds_left = 30;
    loads = s_loads;
    host_clock_advance_us(1000000);
    ui_server_service();
    CHECK(strstr(s_state, "Valid for 10 minutes") && !strstr(s_state, "\"left\"") && s_loads == loads, "e-paper counts down", of);
    s_epd = false;
}

/* A tap on the screen's first button, with the verb the document's state gives it. */
static bool first_button_tap(void)
{
    char verb[48];
    return ui_server_verb(member("go_verb", verb, sizeof(verb)), NULL);
}

/* Done works at once although the join is closed by then, and closing it frees the join under another screen too. */
static void paired_done(void)
{
    const char *of = "Done after pairing";
    join_shows(5);
    s_join_open = false;
    int locks = s_locks, redraws = s_app_redraws;
    s_step[0] = '\0';
    CHECK(first_button_tap() && s_locks == locks + 1 && !strcmp(s_step, "skip"), "the button does nothing", of);
    CHECK(s_app_redraws == redraws + 1, "the screen the server sent meanwhile is not drawn", of);
    settle();
    CHECK(s_locks == locks + 1, "the screen closes a second time", of);
    CHECK(!ui_server_verb("sys.server.skip", NULL), "a verb is taken with no pairing screen up", of);
    join_shows(5);
    s_join_open = false;
    s_step[0] = '\0';
    s_document_id++;   /* the server's first screen */
    settle();
    CHECK(s_locks == locks + 1 && !strcmp(s_step, "skip"), "the join is kept for good once another screen covers it", of);
}

/* The server's first screen may open its app under the paired screen: closing that screen leaves the app open. */
static void paired_into_an_app(void)
{
    const char *of = "the server's app opened under the paired screen";
    s_app_at_home = false;
    join_shows(5);
    int locks = s_locks, redraws = s_app_redraws;
    settle();
    CHECK(s_locks == locks, "the panel goes home and closes it", of);
    CHECK(s_app_redraws == redraws + 1, "its screen is not drawn", of);
    s_app_at_home = true;
}

/* The paired screen and Not now's last screen close by themselves; a screen that took the glass meanwhile stays. */
static void two_screens_close(void)
{
    const char *of = "a screen that closes";
    join_shows(5);
    int locks = s_locks, redraws = s_app_redraws;
    settle();
    CHECK(s_locks == locks + 1 && !strcmp(s_step, "skip"), "the paired screen stays up", of);
    CHECK(s_app_redraws == redraws + 1, "the screen the server sent meanwhile is not drawn", of);
    join_shows(0);
    settle();
    CHECK(s_locks == locks + 1, "the looking screen closes", of);
    ui_server_verb("sys.server.skip", NULL);
    CHECK(strstr(s_state, "You can pair later") && !strstr(s_state, "skip_verb"), "Not now does not say where to go on", of);
    settle();
    CHECK(s_locks == locks + 2, "the Not now screen stays up", of);
    CHECK(s_app_redraws == redraws + 1, "an unpaired panel redraws an app for a server it has not", of);
    ui_server_verb("sys.server", NULL);
    ui_server_verb("sys.server.skip", NULL);
    s_document_id++;
    settle();
    CHECK(s_locks == locks + 2, "a closing screen covers the one that came after it", of);
    ui_server_verb("sys.server", NULL);
    ui_server_verb("sys.server.skip", NULL);
    ui_server_verb("sys.server.leave", NULL);
    CHECK(s_locks == locks + 3, "OK does not close it at once", of);
    settle();
    CHECK(s_locks == locks + 3, "its timer closes it a second time", of);
}

/* The three steps of a person's own MQTT server: what each says, what is kept, and the ways in and out. @req UI-216 */
static void own_server(void)
{
    const char *of = "an MQTT server of one's own";
    join_shows(0);
    CHECK(strstr(s_state, "\"go\":\"MQTT server\"") && ui_server_verb("sys.server.own", NULL), "the looking screen does not lead to it", of);
    CHECK(strstr(s_state, "\"typing\":1") && strstr(s_state, "MQTT server address"), "no address is asked for", of);
    ui_server_verb("sys.server.type", "nonsense");
    CHECK(strstr(s_state, "That is not an address") && strstr(s_state, "\"typing\":1"), "a wrong address is taken", of);
    int before = s_loads;
    s_join_changed();
    CHECK(s_loads == before, "the join's news draws over the field", of);
    ui_server_verb("sys.server.type", "192.168.1.20");
    CHECK(strstr(s_state, "\"typing\":2") && strstr(s_state, "User name"), "no user name is asked for", of);
    ui_server_verb("sys.server.type", "kitchen");
    CHECK(strstr(s_state, "\"typing\":3") && strstr(s_state, "Not encrypted"), "the password is asked for without saying it is not encrypted", of);
    CHECK(!strstr(s_state, "kitchen"), "what was typed is put into a screen's state", of);
    ui_server_verb("sys.server.type", "s3cret");
    CHECK(!strcmp(s_own_kept, "mqtt://192.168.1.20|kitchen|s3cret"), "the server is not kept as typed", of);
    CHECK(strstr(s_state, "could not be saved") && !strstr(s_state, "s3cret"), "a server that was not kept is not said", of);
    ui_server_verb("sys.server.back", NULL);
    ui_server_verb("sys.server.type", "mqtts://mqtt.example.org");
    ui_server_verb("sys.server.type", "kitchen");
    CHECK(!strstr(s_state, "Not encrypted"), "an encrypted server is called not encrypted", of);
    ui_server_verb("sys.server.back", NULL);
    s_own_kept[0] = '\0';
    ui_server_verb("sys.server.type", "");
    CHECK(!strcmp(s_own_kept, "mqtts://mqtt.example.org||"), "a server with no login asks for a password", of);
    ui_server_verb("sys.server.back", NULL);
    ui_server_verb("sys.server.back", NULL);
    CHECK(strstr(s_state, "Looking for Home Assistant"), "Back does not lead to where it was opened", of);
    s_join.phase = CAP_MQTT_JOIN_TYPING;
    s_join_changed();
    ui_server_verb("sys.server.type", "mqtt://192.168.1.20");
    CHECK(strstr(s_state, "\"typing\":2"), "an MQTT address typed for Home Assistant's is refused", of);
    s_join_open = false;
    s_document_id++;
    ui_server_service();
    CHECK(!ui_server_verb("sys.server.own", NULL), "with Home Assistant kept another server is taken without forgetting it", of);
    s_own_server = "mqtt://192.168.1.20:1883";
    s_own_ask = true;
    int locks = s_locks;
    ui_server_service();
    CHECK(strstr(s_state, "MQTT server address"), "the kept own server cannot be changed", of);
    ui_server_verb("sys.server.back", NULL);
    CHECK(s_locks == locks + 1, "Back does not give the glass back", of);
    s_own_server = NULL;
}

static int own_states_write(const char *directory)
{
    char path[512];
    static const char *const OWN[] = {"20-own-address", "21-own-mistyped", "22-own-user", "23-own-password", "24-own-not-kept"};
    static const char *const TYPED[] = {NULL, "nonsense", "192.168.1.20", "kitchen", "s3cret"};
    for (int german = 0; german < 2; german++) {
        s_language = german ? "de" : "en";
        join_shows(0);
        for (size_t index = 0; index < sizeof OWN / sizeof OWN[0]; index++) {
            ui_server_verb(index ? "sys.server.type" : "sys.server.own", TYPED[index]);
            snprintf(path, sizeof(path), "%s/%s.%s.%s.json", directory, OWN[index], s_language, s_document);
            FILE *file = fopen(path, "w");
            if (!file || fputs(s_state, file) < 0 || fclose(file)) return 1;
        }
    }
    return 0;
}

static int join_states_write(const char *directory)
{
    char path[512];
    for (size_t index = 0; index <= JOIN_COUNT; index++) {
        for (int german = 0; german < 2; german++) {
            s_language = german ? "de" : "en";
            join_shows(index < JOIN_COUNT ? index : 0);
            if (index == JOIN_COUNT) ui_server_verb("sys.server.skip", NULL);
            snprintf(path, sizeof(path), "%s/%s.%s.%s.json", directory, index < JOIN_COUNT ? JOINS[index].name : "15-not-now",
                     s_language, s_document);
            FILE *file = fopen(path, "w");
            if (!file || fputs(s_state, file) < 0 || fclose(file)) return 1;
        }
    }
    return own_states_write(directory);
}

/* Forget server only for a server the capability lets go, and only after its confirm. */
static void forget_asks_first(void)
{
    const char *of = "forget server";
    s_forgettable = false;
    ui_server_verb("sys.server.forget", NULL);
    ui_server_verb("sys.server.forget_go", NULL);
    CHECK(!ui_server_forgettable() && !ui_server_forget_asking() && !s_forgets,
          "a server the capability does not let go is offered to forget", of);
    s_forgettable = true;
    CHECK(ui_server_verb("sys.server.forget", NULL) && ui_server_forget_asking() && !s_forgets,
          "a tap on Forget server erases before it asks", of);
    CHECK(ui_server_verb("sys.server.forget_cancel", NULL) && !ui_server_forget_asking() && !s_forgets,
          "Cancel does not keep the server", of);
    ui_server_verb("sys.server.forget_go", NULL);
    CHECK(!s_forgets, "a confirm with no ask erases", of);
    ui_server_verb("sys.server.forget", NULL);
    CHECK(ui_server_verb("sys.server.forget_go", NULL) && s_forgets == 1 && s_esp_restarts == 1,
          "the confirm does not erase and restart", of);
}

int main(int argc, char **argv)
{
    radio_reset();
    ui_wifi_show();
    settle();   /* the first scan of a boot, which hears nothing */
    if (argc == 4 && !strcmp(argv[1], "--state")) {
        radio_reset();
        radio_hears(atoi(argv[2]));
        scan();
        FILE *file = fopen(argv[3], "w");
        return !file || fputs(s_state, file) < 0 || fclose(file);
    }
    if (argc == 3 && !strcmp(argv[1], "--join")) {
        return join_states_write(argv[2]);
    }
    static const int counts[] = {1, 8, 9, 30, 63, 64, 80};
    for (size_t index = 0; index < sizeof(counts) / sizeof(counts[0]); index++) {
        every_row_picks(counts[index]);
    }
    one_row_per_name();
    names_arrive_whole();
    a_hidden_network();
    an_unsaved_network();
    the_confirmed_network_is_the_one_joined();
    every_phase_has_its_screen();
    server_join();
    code_counts_down();
    two_screens_close();
    own_server();
    paired_into_an_app();
    paired_done();
    forget_asks_first();
    printf(s_failures ? "wifi picker: %d FAILED\n" : "wifi picker: ok\n", s_failures);
    return s_failures != 0;
}
