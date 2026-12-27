/* @req PROV-2 @req SEC-36 @req UI-212
 * A panel with no server finds one on its LAN and shows the code its owner types into it. The browse, the guest session
 * and the check of the signed login belong to the MQTT capability (cap_mqtt.h), which says the phase; the words of each
 * phase, in both languages, are here, and one document draws them all (pair.lumi.json). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "builtin_doc.h"
#include "esp_err.h"
#include "lumilang.h"
#include "panel.h"
#include "panel_gesture.h"
#include "plug.h"
#include "server_join.h"

static const char *TAG = "ui.server";

#define STATE_MAX 768               /* the longest words, a 47-byte name and two buttons */
#define CLOSES_AFTER_MS 4000        /* the paired and the Not now screen, read and done with */
/* The screen's verbs are the runtime's, so the core names them and hands the capability its steps (cap_mqtt.h). */
#define VERB_SERVER "sys.server"
#define VERB_TYPE   "sys.server.type"
#define VERB_HAND   "sys.server.hand"
#define VERB_AGAIN  "sys.server.again"
#define VERB_BACK   "sys.server.back"
#define VERB_SKIP   "sys.server.skip"
#define VERB_LEAVE  "sys.server.leave"
#define VERB_FORGET "sys.server.forget"
#define VERB_FORGET_GO "sys.server.forget_go"
#define VERB_FORGET_CANCEL "sys.server.forget_cancel"

/* The MQTT capability's (cap_mqtt.h 2.0); weak so an image without it links, and then nothing here is offered. */
__attribute__((weak)) bool cap_mqtt_join_open(void);
__attribute__((weak)) bool cap_mqtt_join_read(cap_mqtt_join_t *join);
__attribute__((weak)) bool cap_mqtt_join_step(const char *step, const char *text);
__attribute__((weak)) void cap_mqtt_join_watch(void (*changed)(void));
__attribute__((weak)) bool cap_mqtt_forgettable(void);
__attribute__((weak)) bool cap_mqtt_forget(void);
__attribute__((weak)) bool cap_mqtt_join_asked(void);
/* The panel's language setting, such as `de`; an image without the setting speaks English. */
__attribute__((weak)) const char *plug_language(void);

enum { ENGLISH, GERMAN, LANGUAGES };
typedef const char *words_t[LANGUAGES];

typedef struct {
    words_t word;
    const char *icon;   /* what a round panel's button shows instead */
    const char *verb;
} button_t;

static const button_t NOT_NOW = {{"Not now", "Nicht jetzt"}, "\uf00d", VERB_SKIP};
static const button_t BY_HAND = {{"Set up by hand", "Selbst einrichten"}, "\uf11c", VERB_HAND};
static const button_t NEW_CODE = {{"New code", "Neuer Code"}, "\uf021", VERB_AGAIN};
static const button_t TRY_AGAIN = {{"Try again", "Erneut versuchen"}, "\uf021", VERB_AGAIN};
static const button_t BACK = {{"Back", "Zurück"}, "\uf053", VERB_BACK};
static const button_t DONE = {{"Done", "Fertig"}, "\uf00c", VERB_LEAVE};
static const button_t LATER_OK = {{"OK", "OK"}, "\uf00c", VERB_LEAVE};

typedef struct {
    const char *mark;   /* home, ok, alert or "" */
    bool busy;          /* the ring turns: the panel goes on by itself */
    bool quiet;         /* the first button is not what the person is here for */
    words_t title, text;   /* a `%s` in `text` is the server's name */
    const button_t *go, *skip;
} screen_t;

/* A round panel's one line in place of title and text, while it shows a code. */
static const words_t BRIEFS[] = {
    {"Enter it in Home Assistant", "Gib ihn in Home Assistant ein"},
    {"Wrong. Enter it again", "Falsch. Gib ihn noch mal ein"},
    {"Enter this new one", "Gib diesen neuen ein"}};
_Static_assert(CAP_MQTT_JOIN_WRONG_CODE == CAP_MQTT_JOIN_CODE + 1 && CAP_MQTT_JOIN_NEW_CODE == CAP_MQTT_JOIN_CODE + 2,
               "BRIEFS follows the phases that show a code");

static const screen_t SCREENS[CAP_MQTT_JOIN_PHASES] = {
    [CAP_MQTT_JOIN_LOOKING] = {"home", true, false, {"The panel is looking", "Home Assistant wird gesucht"},
        {"It searches your network for Home Assistant.", "Das dauert ein paar Sekunden."}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_NO_NETWORK] = {"alert", true, false, {"The panel has no Wi-Fi", "Das Panel hat kein WLAN"},
        {"Pairing goes on once the Wi-Fi is back.", "Das Koppeln geht weiter, sobald das WLAN wieder da ist."}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_NOTHING] = {"alert", false, false, {"The panel found nothing", "Das Panel findet nichts"},
        {"Is Home Assistant on the same network? The panel keeps looking.",
         "Ist Home Assistant im selben Netzwerk? Das Panel sucht weiter."}, &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_OUTDATED] = {"alert", false, false, {"Home Assistant needs an update", "Home Assistant braucht ein Update"},
        {"Update LumiLang in Home Assistant. The panel keeps looking.", "Aktualisiere LumiLang in Home Assistant. Das Panel sucht weiter."},
        &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_CONNECTING] = {"home", true, false, {"The panel is connecting", "Das Panel verbindet sich"},
        {"It is contacting %s.", "Es meldet sich bei %s."}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_UNREACHABLE] = {"alert", false, false, {"The panel gets no answer", "Das Panel bekommt keine Antwort"},
        {"Is %s running? The panel keeps trying.", "Läuft %s? Das Panel versucht es weiter."}, &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_CODE] = {"", false, true, {"Pairing code", "Kopplungscode"},
        {"In Home Assistant, open LumiLang, choose Panels and enter this code.",
         "Öffne LumiLang in Home Assistant, wähle Panels und gib diesen Code ein."},
        &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_WRONG_CODE] = {"", false, true, {"Wrong code", "Falscher Code"},
        {"Compare it with this one and enter it again.", "Vergleiche ihn mit diesem und gib ihn noch einmal ein."},
        &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_NEW_CODE] = {"", false, true, {"New code", "Neuer Code"},
        {"Enter this one in Home Assistant.", "Gib diesen in Home Assistant ein."},
        &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_LOST] = {"home", true, true, {"The panel lost contact", "Das Panel hat keinen Kontakt"},
        {"Is %s running? The code comes back once it answers.", "Läuft %s? Der Code erscheint wieder, sobald es antwortet."},
        &TRY_AGAIN, &NOT_NOW},
    [CAP_MQTT_JOIN_JOINED] = {"ok", false, false, {"The panel is paired", "Das Panel ist gekoppelt"},
        {"The first screen appears in a moment.", "Gleich erscheint der erste Bildschirm."}, &DONE, NULL},
    [CAP_MQTT_JOIN_EXPIRED] = {"alert", false, false, {"The code has expired", "Der Code ist abgelaufen"},
        {"A code is valid for ten minutes.", "Ein Code gilt zehn Minuten."}, &NEW_CODE, &NOT_NOW},
    [CAP_MQTT_JOIN_REFUSED] = {"alert", false, false, {"Pairing was not finished", "Es hat nicht geklappt"},
        {"This panel was not added. Try again with a new code.",
         "Das Panel wurde nicht hinzugefügt. Versuche es mit einem neuen Code."}, &NEW_CODE, &NOT_NOW},
    [CAP_MQTT_JOIN_TYPING] = {"", false, false, {"Set up by hand", "Selbst einrichten"},
        {"Type the address of Home Assistant. Enter on the keyboard connects.",
         "Tippe die Adresse von Home Assistant ein. Enter auf der Tastatur verbindet."}, NULL, &BACK},
    [CAP_MQTT_JOIN_MISTYPED] = {"", false, false, {"That is no address", "Das ist keine Adresse"},
        {"Type it like 192.168.1.20. Enter on the keyboard connects.",
         "Tippe sie wie 192.168.1.20 ein. Enter auf der Tastatur verbindet."}, NULL, &BACK},
};
static const screen_t LATER = {"home", false, false, {"You can pair later", "Du kannst später koppeln"},
    {"You will find it in Settings.", "Du findest es in den Einstellungen."}, &LATER_OK, NULL};

static uint64_t s_shown;
static bool s_forget_asking;   /* Settings shows the forget confirm instead of its row */

static bool s_later;          /* Not now was tapped: its last screen is up */
static uint32_t s_drawn;      /* the state on the glass, hashed: a redraw would empty a half-typed address */
static int64_t s_closes_us;   /* when a screen that is read and done with goes; 0: none is up */

typedef struct {
    char *text;
    size_t used;
    bool full;
} state_t;

__attribute__((format(printf, 2, 3))) static void put(state_t *state, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(state->text + state->used, STATE_MAX - state->used, format, arguments);
    va_end(arguments);
    state->full |= written < 0 || (size_t) written >= STATE_MAX - state->used;
    state->used += state->full ? 0 : (size_t) written;
}

static int language(void)
{
    const char *tag = plug_language ? plug_language() : NULL;
    return tag && !strncmp(tag, "de", 2) ? GERMAN : ENGLISH;
}

static void put_button(state_t *state, const char *key, const button_t *button)
{
    if (button) {
        put(state, ",\"%s\":\"%s\",\"%s_icon\":\"%s\",\"%s_verb\":\"%s\"", key, button->word[language()], key, button->icon,
            key, button->verb);
    }
}

/* The screen's state. @req SEC-36: the code goes nowhere else. */
static bool state_write(state_t *state)
{
    cap_mqtt_join_t join = {0};
    if (!s_later && !(cap_mqtt_join_read && cap_mqtt_join_read(&join))) {
        return false;
    }
    const screen_t *screen = s_later ? &LATER : &SCREENS[join.phase];
    const char *text = screen->text[language()], *gap = strstr(text, "%s");
    size_t digits = join.phase - CAP_MQTT_JOIN_CODE;
    const char *brief = !s_later && digits < sizeof BRIEFS / sizeof BRIEFS[0] ? BRIEFS[digits][language()] : "";
    put(state, "{\"mark\":\"%s\",\"busy\":%d,\"quiet\":%d,\"typing\":%d,\"brief\":\"%s\",\"title\":\"%s\"", screen->mark,
        screen->busy, screen->quiet, join.phase == CAP_MQTT_JOIN_TYPING || join.phase == CAP_MQTT_JOIN_MISTYPED,
        brief, screen->title[language()]);
    put(state, ",\"text\":\"%.*s%s%s\"", gap ? (int) (gap - text) : (int) strlen(text), text,
        !gap ? "" : join.server[0] ? join.server : "Home Assistant", gap ? gap + 2 : "");
    if (join.code[0]) {
        put(state, ",\"code\":%lu", strtoul(join.code, NULL, 10));   /* the document draws all six digits, leading zeros too */
    }
    put_button(state, "go", screen->go);
    put_button(state, "skip", screen->skip);
    put(state, "}");
    return !state->full;
}

/* The glass back to the panel: the server's first screen once it sends one, the lock screen till then. */
static void leave(void)
{
    bool paired = !s_later;   /* the only other screen with a Done button is the pair-later one */
    s_closes_us = 0;
    s_later = false;
    s_shown = 0;
    cap_mqtt_join_watch(NULL);
    ui_settings_took_back();
    /* The server sends its first screen while this one still holds the glass, and its app may be open by now:
     * going home would close it. */
    if (!paired || !plug_active() || plug_at_home()) {
        panel_home();   /* @req UI-213 */
    }
    if (paired && plug_active()) plug_refresh(NULL);
}

static bool up(void)
{
    return s_shown && s_shown == lumilang_doc_id();
}

static uint32_t text_hash(const char *text)
{
    uint32_t hash = 2166136261u;
    for (; *text; text++) hash = (hash ^ (uint8_t) *text) * 16777619u;
    return hash;
}

static void draw(void)
{
    state_t state = {.text = malloc(STATE_MAX)};
    if (!state.text || !state_write(&state)) {
        ESP_LOGE(TAG, "the server screen has no state - leaving what is on the glass");
        free(state.text);
        return;
    }
    uint32_t hash = text_hash(state.text);
    if (up() && hash == s_drawn) {
        free(state.text);
        return;
    }
    char *doc = builtin_doc("pair");
    lumilang_report_t report;
    if (!doc || lumilang_load_local(doc, state.text, &report) != ESP_OK) {
        ESP_LOGE(TAG, "the server screen did not render - leaving what is on the glass");
    } else {
        s_shown = lumilang_doc_id();
        s_drawn = hash;
        if (!s_closes_us && strstr(state.text, "\"" VERB_LEAVE "\"")) {
            s_closes_us = esp_timer_get_time() + CLOSES_AFTER_MS * 1000LL;
        }
    }
    free(doc);
    free(state.text);
}

/* The join's watcher: a change redraws the screen while it is up. */
static void changed(void)
{
    if (!s_later && up()) {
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

void ui_server_forget_drop(void)
{
    s_forget_asking = false;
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
    s_later = false;
    s_closes_us = 0;
    ui_settings_hide();
    ui_settings_hand_off();   /* no app's view covers it till the person leaves @req SEC-32 */
    cap_mqtt_join_watch(changed);
    cap_mqtt_join_step("look", NULL);   /* only a join that has done nothing yet looks; an open code stays */
    draw();
}

/* Once a boot, online with no server, the join takes the glass; not while an update holds it, which would block its restore.
 * @req PROV-2 @req UI-13 */
static void offer_once(void)
{
#if !PANEL_SIM
    static uint32_t asked_ms;
    static bool offered;
    uint32_t now_ms = (uint32_t) (esp_timer_get_time() / 1000);
    if (offered || lumilang_unloaded() || now_ms - asked_ms < 1000) {
        return;
    }
    asked_ms = now_ms;
    if (!panel_updating() || !panel_wifi_is_connected()) {
        return;
    }
    offered = true;
    if (ui_server_available()) {
        show();
    }
#endif
}

void ui_server_service(void)
{
    offer_once();
    /* The remote screen's Pair, taken here and not inside its tap; left waiting while an update holds the glass. */
    if (!lumilang_unloaded() && cap_mqtt_join_asked && cap_mqtt_join_asked()) {
        show();
    }
    if (!s_closes_us || esp_timer_get_time() < s_closes_us) {
        return;
    }
    s_closes_us = 0;
    cap_mqtt_join_step("skip", NULL);   /* the join ends even where the server's screen already covers this one */
    if (up()) {
        leave();
    }
}

/* The capability's step for one of the screen's verbs, or NULL for another verb. */
static const char *step_of(const char *verb)
{
    return !strcmp(verb, VERB_SERVER) ? "look"
         : !strcmp(verb, VERB_TYPE) ? "type"
         : !strcmp(verb, VERB_HAND) ? "hand"
         : !strcmp(verb, VERB_AGAIN) ? "again"
         : !strcmp(verb, VERB_BACK) ? "back"
         : !strcmp(verb, VERB_SKIP) || !strcmp(verb, VERB_LEAVE) ? "skip"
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
    if (!step || (!up() && !s_later && !ui_server_available())) {   /* a finished join is closed, its Done button is not */
        return false;
    }
    if (!strcmp(verb, VERB_SERVER)) {
        show();
        return true;
    }
    cap_mqtt_join_step(step, text);
    if (!strcmp(verb, VERB_LEAVE)) {
        leave();
        return true;
    }
    s_later |= !strcmp(verb, VERB_SKIP);
    draw();
    return true;
}
