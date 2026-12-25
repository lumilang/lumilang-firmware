/* @req PROV-2 @req SEC-36
 * A panel with no server finds one on its LAN and shows the code its owner types into it. The browse, the guest session,
 * the check of the signed login and the screen's state belong to the MQTT capability (cap_mqtt.h); this screen draws
 * that state and passes its verbs back. */
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"

#include "builtin_doc.h"
#include "esp_err.h"
#include "lumilang.h"
#include "panel.h"

static const char *TAG = "ui.server";

#define STATE_MAX 1536              /* the status and eight rows of 48-byte names, as the capability writes them */
/* The screen's verbs are the runtime's, so the core names them and hands the capability its steps (cap_mqtt.h). */
#define VERB_SERVER "sys.server"
#define VERB_PICK   "sys.server.pick."   /* the capability appends the row's index */
#define VERB_TYPE   "sys.server.type"
#define VERB_AGAIN  "sys.server.again"
#define VERB_SKIP   "sys.server.skip"
#define VERB_FORGET "sys.server.forget"
#define VERB_FORGET_GO "sys.server.forget_go"
#define VERB_FORGET_CANCEL "sys.server.forget_cancel"
/* picker.lumi.json, which the Wi-Fi screen shares: its buttons emit the verbs the state names. */
#define PICKER_VERBS "\"go_verb\":\"" VERB_AGAIN "\",\"skip_verb\":\"" VERB_SKIP "\","

/* The MQTT capability's (cap_mqtt.h 1.6); weak so an image without it links, and then nothing here is offered. */
__attribute__((weak)) bool cap_mqtt_join_open(void);
__attribute__((weak)) bool cap_mqtt_join_state(char *state, size_t room, const char *row_verb, const char *members);
__attribute__((weak)) bool cap_mqtt_join_step(const char *step, const char *text);
__attribute__((weak)) void cap_mqtt_join_watch(void (*changed)(void));
__attribute__((weak)) bool cap_mqtt_forgettable(void);
__attribute__((weak)) bool cap_mqtt_forget(void);

static uint64_t s_shown;
static bool s_offered;
static bool s_forget_asking;   /* Settings shows the forget confirm instead of its row */

/* The join's state on the heap, or NULL when no join is open. */
static char *state_new(void)
{
    char *state = cap_mqtt_join_state ? malloc(STATE_MAX) : NULL;
    if (state && !cap_mqtt_join_state(state, STATE_MAX, VERB_PICK, PICKER_VERBS)) {
        free(state);
        state = NULL;
    }
    return state;
}

static void draw(void)
{
    char *state = state_new(), *doc = state ? builtin_doc("picker") : NULL;
    lumilang_report_t report;
    if (!doc || lumilang_load_local(doc, state, &report) != ESP_OK) {
        ESP_LOGE(TAG, "the server screen did not render - leaving what is on the glass");
    } else {
        s_shown = lumilang_doc_id();
    }
    free(doc);
    free(state);
}

/* The join's watcher: a change redraws the screen while it is up. */
static void changed(void)
{
    if (s_shown && s_shown == lumilang_doc_id()) {
        draw();
    }
}

bool ui_server_available(void)
{
    return cap_mqtt_join_open && cap_mqtt_join_open();
}

bool ui_server_forgettable(void)
{
    return cap_mqtt_forgettable && cap_mqtt_forgettable();
}

bool ui_server_forget_asking(void)
{
    return s_forget_asking && ui_server_forgettable();
}

/* Forget server asks first: it erases the login and restarts into a new join. */
static bool forget_verb(const char *verb)
{
    bool go = !strcmp(verb, VERB_FORGET_GO);
    if (!go && strcmp(verb, VERB_FORGET) && strcmp(verb, VERB_FORGET_CANCEL)) {
        return false;
    }
    if (go && s_forget_asking && cap_mqtt_forget && cap_mqtt_forget()) {
        esp_restart();
    }
    s_forget_asking = !strcmp(verb, VERB_FORGET) && ui_server_forgettable();
    ui_settings_show();
    return true;
}

static void show(void)
{
    ui_settings_hide();
    ui_settings_hand_off();   /* no app's view covers it till the person leaves @req SEC-32 */
    cap_mqtt_join_watch(changed);
    cap_mqtt_join_step("look", NULL);   /* only a join that has done nothing yet looks; an open code stays */
    draw();
}

/* The lock screen's timer, which runs from boot: once a boot, online and with no server, this screen takes the glass. */
bool ui_server_offer(void)
{
    if (s_offered || !panel_wifi_is_connected()) {
        return false;
    }
    s_offered = true;
    if (!ui_server_available()) {
        return false;
    }
    show();
    return true;
}

/* The capability's step for one of the screen's verbs, or NULL for another verb. */
static const char *step_of(const char *verb)
{
    return !strcmp(verb, VERB_SERVER) ? "look"
         : !strncmp(verb, VERB_PICK, sizeof VERB_PICK - 1) ? verb + sizeof VERB_SERVER   /* pick.<n> */
         : !strcmp(verb, VERB_TYPE) ? "type"
         : !strcmp(verb, VERB_AGAIN) ? "again"
         : !strcmp(verb, VERB_SKIP) ? "skip"
         : NULL;
}

bool ui_server_verb(const char *verb, const char *text)
{
    if (!verb) {
        return false;
    }
    if (forget_verb(verb)) {
        return true;
    }
    const char *step = step_of(verb);
    if (!step || !ui_server_available()) {
        return false;
    }
    if (!strcmp(verb, VERB_SERVER)) {
        show();
        return true;
    }
    cap_mqtt_join_step(step, text);
    if (!strcmp(verb, VERB_SKIP)) {
        cap_mqtt_join_watch(NULL);
        s_shown = 0;
        ui_settings_took_back();
        ui_lock_show();
    } else {
        draw();
    }
    return true;
}
