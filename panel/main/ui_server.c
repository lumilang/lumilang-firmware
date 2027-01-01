/* @req PROV-2 @req SEC-36 @req UI-212
 * A panel with no server finds one on its LAN and shows the code its owner types into it. The browse, the guest session
 * and the check of the signed login belong to the MQTT capability (cap_mqtt.h), which says the phase; the words of each
 * phase, in both languages, are here, and one document draws them all (pair.lumi.json). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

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

#define STATE_MAX 1280              /* the longest words, the three steps, a 47-byte name and two keys */
#define CLOSES_AFTER_MS 4000        /* the paired and the Not now screen, read and done with */
#define READ_LEAST_MS 1300          /* the paired screen is up this long at least, even when the first design is ready */
/* The screen's verbs are the runtime's, so the core names them and hands the capability its steps (cap_mqtt.h). */
#define VERB_SERVER "sys.server"
#define VERB_TYPE   "sys.server.type"
#define VERB_HAND   "sys.server.hand"
#define VERB_AGAIN  "sys.server.again"
#define VERB_BACK   "sys.server.back"
#define VERB_SKIP   "sys.server.skip"
#define VERB_LEAVE  "sys.server.leave"
#define VERB_OWN    "sys.server.own"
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
/* 1.9: a person's own MQTT server. */
__attribute__((weak)) const char *cap_mqtt_own(void);
__attribute__((weak)) bool cap_mqtt_own_address(const char *typed, char address[CAP_MQTT_ADDRESS_MAX]);
__attribute__((weak)) bool cap_mqtt_own_keep(const char *address, const char *user, const char *password);
__attribute__((weak)) bool cap_mqtt_own_asked(void);
/* An e-paper panel draws no countdown and no motion: a frame a second for ten minutes. */
__attribute__((weak)) bool panel_display_is_epd(void);
/* The panel's language setting, such as `de`; an image without the setting speaks English. */
__attribute__((weak)) const char *plug_language(void);

enum { ENGLISH, GERMAN, LANGUAGES };
typedef const char *words_t[LANGUAGES];

typedef struct {
    words_t word;
    const char *icon;   /* what a round panel's button shows instead */
    const char *verb;
    bool quiet;         /* not what the person is here for: drawn as the second key */
} button_t;

static const button_t NOT_NOW = {{"Not now", "Später"}, "\uf00d", VERB_SKIP, true};
static const button_t BY_HAND = {{"Type the address", "Adresse eingeben"}, "\uf11c", VERB_HAND, true};
static const button_t OWN = {{"MQTT server", "MQTT-Server"}, "\uf11c", VERB_OWN, true};
static const button_t NEW_CODE = {{"New code", "Neuer Code"}, "\uf021", VERB_AGAIN, false};
static const button_t TRY_AGAIN = {{"Try again", "Wiederholen"}, "\uf021", VERB_AGAIN, false};
static const button_t BACK = {{"Back", "Zurück"}, "\uf053", VERB_BACK, true};
static const button_t DONE = {{"Done", "Fertig"}, "\uf00c", VERB_LEAVE, false};
static const button_t LATER_OK = {{"OK", "OK"}, "\uf00c", VERB_LEAVE, false};

/* The drawing in pair.lumi.json: a small light and the house it looks for. */
enum { FAR, SEARCHING, AT_DOOR, SENT_BACK, HOME, NO_HOUSE, KEPT_AWAY };

typedef struct {
    uint8_t scene;
    const char *mark;        /* before the title: ok, warn, bad or none */
    words_t title, text;     /* a `%s` in `text` is the server's name */
    words_t brief;           /* a round panel's one line in place of title and text */
    const button_t *go, *skip;
} screen_t;

static const screen_t SCREENS[CAP_MQTT_JOIN_PHASES] = {
    [CAP_MQTT_JOIN_LOOKING] = {SEARCHING, NULL,
        {"Looking for Home Assistant …", "Home Assistant wird gesucht …"},
        {"This takes a few seconds.", "Das dauert ein paar Sekunden."},
        {"Looking for Home Assistant …", "Home Assistant wird gesucht …"}, &OWN, &NOT_NOW},
    [CAP_MQTT_JOIN_NO_NETWORK] = {FAR, "warn",
        {"The Wi-Fi is out of reach", "Das WLAN ist nicht erreichbar"},
        {"Pairing goes on once the Wi-Fi is back.", "Das Koppeln geht weiter, sobald das WLAN wieder da ist."},
        {"The Wi-Fi is out of reach", "Das WLAN ist nicht erreichbar"}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_NOTHING] = {NO_HOUSE, "warn",
        {"No Home Assistant found", "Kein Home Assistant gefunden"},
        {"Is the LumiLang integration installed?", "Ist die LumiLang-Integration installiert?"},
        {"No Home Assistant found", "Kein Home Assistant gefunden"}, &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_OUTDATED] = {KEPT_AWAY, "warn",
        {"Home Assistant needs an update", "Home Assistant braucht ein Update"},
        {"Update LumiLang there. The panel keeps looking.", "Aktualisiere dort LumiLang. Das Panel sucht weiter."},
        {"Update LumiLang in Home Assistant", "Aktualisiere LumiLang in Home Assistant"}, &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_CONNECTING] = {AT_DOOR, NULL,
        {"Connecting …", "Verbindung wird hergestellt …"}, {"It is contacting %s.", "Es meldet sich bei %s."},
        {"Connecting …", "Verbinde …"}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_UNREACHABLE] = {KEPT_AWAY, "warn",
        {"Home Assistant does not answer", "Home Assistant antwortet nicht"},
        {"Is %s running? The panel keeps trying.", "Läuft %s? Das Panel versucht es weiter."},
        {"Home Assistant does not answer", "Home Assistant antwortet nicht"}, &BY_HAND, &NOT_NOW},
    [CAP_MQTT_JOIN_CODE] = {AT_DOOR, NULL,
        {"Type this code in Home Assistant", "Code in Home Assistant eingeben"},
        {"", ""}, {"", ""}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_WRONG_CODE] = {SENT_BACK, "bad",
        {"That code didn't match", "Der Code stimmt nicht"},
        {"", ""},
        {"Wrong code", "Falscher Code"}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_NEW_CODE] = {AT_DOOR, NULL,
        {"New code", "Neuer Code"}, {"", ""}, {"New code", "Neuer Code"}, NULL, &NOT_NOW},
    [CAP_MQTT_JOIN_LOST] = {SENT_BACK, "warn",
        {"The panel lost contact", "Das Panel hat keinen Kontakt"},
        {"Is %s running? The code comes back once it answers.", "Läuft %s? Der Code erscheint wieder, sobald es antwortet."},
        {"The panel lost contact", "Das Panel hat keinen Kontakt"}, &TRY_AGAIN, &NOT_NOW},
    [CAP_MQTT_JOIN_JOINED] = {HOME, "ok",
        {"The panel is paired", "Das Panel ist gekoppelt"},
        {"Your first screen appears soon.", "Dein erster Bildschirm erscheint gleich."},
        {"Paired", "Gekoppelt"}, &DONE, NULL},
    [CAP_MQTT_JOIN_EXPIRED] = {SENT_BACK, "warn",
        {"The code has expired", "Der Code ist abgelaufen"},
        {"A code is valid for ten minutes.", "Ein Code gilt zehn Minuten."},
        {"The code has expired", "Der Code ist abgelaufen"}, &NEW_CODE, &NOT_NOW},
    [CAP_MQTT_JOIN_REFUSED] = {SENT_BACK, "bad",
        {"The panel was not added", "Das Panel wurde nicht hinzugefügt"},
        {"Start again with a new code.", "Beginne mit einem neuen Code von vorn."},
        {"The panel was not added", "Das Panel wurde nicht hinzugefügt"}, &NEW_CODE, &NOT_NOW},
    [CAP_MQTT_JOIN_TYPING] = {NO_HOUSE, NULL,
        {"Home Assistant address", "Adresse von Home Assistant"},
        {"Enter on the keyboard connects.", "Enter auf der Tastatur verbindet."},
        {"Type the address", "Adresse eingeben"}, &OWN, &BACK},
    [CAP_MQTT_JOIN_MISTYPED] = {NO_HOUSE, "bad",
        {"That is not an address", "Das ist keine Adresse"},
        {"Type it like 192.168.1.20.", "Tippe sie wie 192.168.1.20 ein."},
        {"Not an address", "Keine Adresse"}, NULL, &BACK},
};
static const screen_t LATER = {FAR, NULL, {"You can pair later", "Du kannst später koppeln"},
    {"Any time, in Settings.", "Jederzeit in den Einstellungen."},
    {"Pair later in Settings", "Später in den Einstellungen"}, &LATER_OK, NULL};

/* A person's own MQTT server, typed in three steps; `typing` in pair.lumi.json is the step and so the field. @req UI-216 */
typedef enum { OWN_ADDRESS = 1, OWN_USER, OWN_PASSWORD, OWN_MISTYPED, OWN_NOT_KEPT } own_step_t;
static const screen_t OWN_SCREENS[] = {
    [OWN_ADDRESS] = {NO_HOUSE, NULL, {"MQTT server address", "MQTT-Adresse"},
        {"Put mqtts:// in front if it is encrypted.", "Mit mqtts:// davor ist es verschlüsselt."},
        {"MQTT server", "MQTT-Server"}, NULL, &BACK},
    [OWN_USER] = {NO_HOUSE, NULL, {"User name", "Benutzername"},
        {"Enter with an empty field if there is none.", "Ohne Benutzername einfach Enter."},
        {"User name", "Benutzername"}, NULL, &BACK},
    [OWN_PASSWORD] = {NO_HOUSE, NULL, {"Password", "Passwort"},
        {"Enter saves it and restarts the panel.", "Enter speichert und startet das Panel neu."},
        {"Password", "Passwort"}, NULL, &BACK},
    [OWN_MISTYPED] = {NO_HOUSE, "bad", {"That is not an address", "Das ist keine Adresse"},
        {"Type it like 192.168.1.20 or 192.168.1.20:1883.", "Tippe sie wie 192.168.1.20 oder 192.168.1.20:1883 ein."},
        {"Not an address", "Keine Adresse"}, NULL, &BACK},
    [OWN_NOT_KEPT] = {NO_HOUSE, "bad", {"This could not be saved", "Das ließ sich nicht speichern"},
        {"Type the user name again, 31 letters at most.", "Gib den Benutzernamen neu ein, höchstens 31 Zeichen."},
        {"Not saved", "Nicht gespeichert"}, NULL, &BACK},
};
/* The password's line where nothing encrypts it: mqtt:// is usual at home, and the person is told. */
static const words_t OWN_PLAIN = {"Not encrypted: others in your network could read it.",
                                  "Nicht verschlüsselt: Andere im Netzwerk könnten es lesen."};

/* What was typed so far, on the heap while the steps are up; the password is never here, it is kept as it is entered. */
static struct {
    own_step_t step;
    bool over_join;   /* opened from the join's screen: Back from the address leads there */
    char address[CAP_MQTT_ADDRESS_MAX];
    char user[32];
} *s_own;

/* What the code screens add: the time left (%u:%02u is minutes and seconds) and what `?` unfolds. */
static const words_t VALID = {"Valid for %u:%02u min", "Noch %u:%02u min gültig"};
static const words_t VALID_STILL = {"Valid for 10 minutes", "10 Minuten gültig"};   /* e-paper */
_Static_assert(CAP_MQTT_JOIN_CODE_S == 600, "VALID_STILL says ten minutes");
static const words_t HELP[] = {
    {"Open Home Assistant.", "Home Assistant öffnen."},
    {"Open Displays, then Panels.", "Displays, dann Panels öffnen."},
    {"Pick the new panel and type the code.", "Neues Panel wählen, Code eingeben."}};
static const words_t HELP_BRIEF = {"In Home Assistant, open Displays, then Panels, and type the code.",
                                   "In Home Assistant: Displays, dann Panels. Code eingeben."};
static const words_t HELP_CLOSE = {"Back", "Zurück"};

static uint64_t s_shown;
static bool s_forget_asking;   /* Settings shows the forget confirm instead of its row */

static bool s_later;          /* Not now was tapped: its last screen is up */
static uint32_t s_drawn;      /* the state on the glass, hashed: a redraw would empty a half-typed address */
static int64_t s_closes_us;   /* when a screen that is read and done with goes; 0: none is up */
static int64_t s_shown_us;    /* when that screen came up */
static int64_t s_beat_us;     /* when the glass moves on by a second; 0: what it shows stands still */
static uint16_t s_beat;       /* counts while the light moves */

typedef struct {
    char *text;
    size_t used;
    size_t room;
    size_t stable;   /* up to what moves by itself, which alone redraws nothing */
    bool moves;      /* the screen changes by itself each second */
    bool full;
} state_t;

__attribute__((format(printf, 2, 3))) static void put(state_t *state, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(state->text + state->used, state->room - state->used, format, arguments);
    va_end(arguments);
    state->full |= written < 0 || (size_t) written >= state->room - state->used;
    state->used += state->full ? 0 : (size_t) written;
}

bool ui_german(void)
{
    const char *tag = plug_language ? plug_language() : NULL;
    return tag && !strncmp(tag, "de", 2);
}

static int language(void)
{
    return ui_german() ? GERMAN : ENGLISH;
}

static void put_button(state_t *state, const char *key, const button_t *button)
{
    if (button) {
        put(state, ",\"%s\":\"%s\",\"%s_icon\":\"%s\",\"%s_verb\":\"%s\"", key, button->word[language()], key, button->icon,
            key, button->verb);
    }
}

static bool epd(void)
{
    return panel_display_is_epd && panel_display_is_epd();
}

/* What changes each second with no news from the join: the time left and the light. A wrong or new code says its time in
 * the round panel's one line. */
static void put_moving(state_t *state, const cap_mqtt_join_t *join)
{
    unsigned left = join->seconds_left;
    if (left) {
        put(state, ",\"valid\":\"");
        put(state, epd() ? VALID_STILL[language()] : VALID[language()], left / 60, left % 60);
        put(state, "\"");
        const char *said = SCREENS[join->phase].brief[language()];
        if (!epd()) {
            put(state, ",\"left\":%u", left * 100 / CAP_MQTT_JOIN_CODE_S);
        }
        if (said[0] && !epd()) {
            put(state, ",\"brief\":\"%s · %u:%02u\"", said, left / 60, left % 60);
        }
    }
    put(state, ",\"beat\":%u", s_beat);
}

static bool typed(cap_mqtt_join_phase_t phase)
{
    return phase == CAP_MQTT_JOIN_TYPING || phase == CAP_MQTT_JOIN_MISTYPED;
}

/* The second ticks while a code counts down, or the light moves: the panel looks or waits at the door. The light stands
 * while someone types; on e-paper nothing ticks. */
static bool moves(const screen_t *screen, const cap_mqtt_join_t *join)
{
    return !epd() && !s_later && !typed(join->phase)
        && (join->seconds_left || screen->scene == SEARCHING || screen->scene == AT_DOOR || screen->scene == NO_HOUSE);
}

/* The code and what `?` unfolds; the document draws all six digits, leading zeros too. */
static void put_code(state_t *state, const char *code)
{
    put(state, ",\"code\":%lu", strtoul(code, NULL, 10));
    put(state, ",\"info\":0,\"help1\":\"%s\",\"help2\":\"%s\",\"help3\":\"%s\",\"help_brief\":\"%s\",\"help_close\":\"%s\"",
        HELP[0][language()], HELP[1][language()], HELP[2][language()], HELP_BRIEF[language()], HELP_CLOSE[language()]);
}

/* The drawing, the mark and the words; a `%s` in a text is the server's name. */
static void put_words(state_t *state, const screen_t *screen, const cap_mqtt_join_t *join, int typing)
{
    const char *text = screen->text[language()], *gap = strstr(text, "%s");
    put(state, "{\"scene\":%d,\"typing\":%d,\"title\":\"%s\"", screen->scene, typing, screen->title[language()]);
    if (screen->mark) {
        put(state, ",\"mark\":\"%s\"", screen->mark);
    }
    if (text[0]) {
        put(state, ",\"text\":\"%.*s%s%s\"", gap ? (int) (gap - text) : (int) strlen(text), text,
            !gap ? "" : join->server[0] ? join->server : "Home Assistant", gap ? gap + 2 : "");
    }
}

/* The screen's state. @req SEC-36: the code goes nowhere else. */
static const int OWN_FIELD[] = {[OWN_ADDRESS] = 1, [OWN_USER] = 2, [OWN_PASSWORD] = 3, [OWN_MISTYPED] = 1, [OWN_NOT_KEPT] = 2};

/* The step's screen, its text the plain-connection one where that is so. */
static screen_t own_screen(void)
{
    screen_t screen = OWN_SCREENS[s_own->step];
    if (s_own->step == OWN_PASSWORD && strncmp(s_own->address, "mqtts:", 6)) memcpy(screen.text, OWN_PLAIN, sizeof screen.text);
    return screen;
}

static bool state_write(state_t *state)
{
    cap_mqtt_join_t join = {0};
    if (!s_own && !s_later && !(cap_mqtt_join_read && cap_mqtt_join_read(&join))) {
        return false;
    }
    screen_t own;
    const screen_t *screen = s_later ? &LATER : &SCREENS[join.phase];
    if (s_own) {
        own = own_screen();
        screen = &own;
    }
    put_words(state, screen, &join, s_own ? OWN_FIELD[s_own->step] : !s_later && typed(join.phase));
    if (join.code[0]) {
        put_code(state, join.code);
    }
    put_button(state, "go", screen->go);
    put_button(state, "skip", screen->skip);
    put(state, ",\"weight\":\"%s\"", screen->go && screen->go->quiet ? "side" : "main");
    state->stable = state->used;
    if (!join.code[0] && screen->brief[language()][0]) {
        put(state, ",\"brief\":\"%s\"", screen->brief[language()]);
    }
    put_moving(state, &join);   /* a still screen too: the light's place is read from the beat */
    put(state, "}");
    state->moves = !s_own && moves(screen, &join);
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

/* `tick`: a second has passed, so what moves is written although the rest stands. A document already up is patched in
 * place by the load, so the motion runs on and what was unfolded stays. */
static void draw(bool tick)
{
    state_t state = {.text = malloc(STATE_MAX), .room = STATE_MAX};
    if (!state.text || !state_write(&state)) {
        ESP_LOGE(TAG, "the server screen has no state - leaving what is on the glass");
        free(state.text);
        return;
    }
    char rest = state.text[state.stable];
    state.text[state.stable] = '\0';
    uint32_t hash = text_hash(state.text);
    state.text[state.stable] = rest;
    if (!tick && up() && hash == s_drawn) {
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
            s_shown_us = esp_timer_get_time();
            s_closes_us = s_shown_us + CLOSES_AFTER_MS * 1000LL;
        }
    }
    s_beat_us = state.moves ? esp_timer_get_time() + 1000000 : 0;   /* a refused load waits a second too */
    free(doc);
    free(state.text);
}

/* Once a second: the time left and the light. lumilang_patch() takes no local document (SEC-20), so the screen is
 * loaded again. */
static void move_on(void)
{
    if (s_beat_us && esp_timer_get_time() >= s_beat_us && up()) {
        s_beat++;
        draw(true);
    }
}

static void own_drop(void)
{
    free(s_own);
    s_own = NULL;
}

/* Typing a server of one's own: while none is kept, or in place of the own one kept; Home Assistant's login is forgotten
 * in Settings first, which asks. */
static bool own_open(void)
{
    bool open = cap_mqtt_join_open && cap_mqtt_join_open();
    if (!cap_mqtt_own_keep || !(open || cap_mqtt_own())) return false;
    bool over_join = up() && !s_later;
    own_drop();
    s_own = calloc(1, sizeof *s_own);
    if (!s_own) return false;
    s_own->step = OWN_ADDRESS;
    s_own->over_join = over_join;
    s_later = false;
    s_closes_us = 0;
    return true;
}

static void own_back(void)
{
    if (s_own->step == OWN_PASSWORD) s_own->step = OWN_USER;
    else if (s_own->step == OWN_USER || s_own->step == OWN_NOT_KEPT) s_own->step = OWN_ADDRESS;
    else {
        bool over_join = s_own->over_join;
        own_drop();
        if (!over_join) {
            leave();
            return;
        }
    }
    draw(false);
}

/* Enter in a step's field. The last one keeps the server and restarts into it, as forgetting one does. */
static void own_take(const char *text)
{
    bool keep = s_own->step == OWN_PASSWORD;
    if (s_own->step == OWN_ADDRESS || s_own->step == OWN_MISTYPED) {
        s_own->step = cap_mqtt_own_address(text, s_own->address) ? OWN_USER : OWN_MISTYPED;
    } else if (!keep) {
        bool fits = strlen(text) < sizeof s_own->user;   /* 31 characters may be more bytes */
        if (fits) strcpy(s_own->user, text);
        s_own->step = fits ? OWN_PASSWORD : OWN_NOT_KEPT;
        keep = fits && !text[0];   /* no login has no password */
        text = "";
    }
    if (keep) {
        if (cap_mqtt_own_keep(s_own->address, s_own->user, text)) esp_restart();
        s_own->step = OWN_NOT_KEPT;
    }
    draw(false);
}

/* The join's watcher: a change redraws the screen while it is up. */
static void changed(void)
{
    if (!s_later && up()) {
        draw(false);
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

/* No app's view covers the screen till the person leaves. @req SEC-32 */
static void take_glass(void)
{
    ui_settings_hide();
    ui_settings_hand_off();
}

static bool own_show(void)
{
    if (!own_open()) return false;
    take_glass();
    draw(false);
    return true;
}

static void show(void)
{
    own_drop();
    s_later = false;
    s_closes_us = 0;
    take_glass();
    cap_mqtt_join_watch(changed);
    cap_mqtt_join_step("look", NULL);   /* only a join that has done nothing yet looks; an open code stays */
    draw(false);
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

/* The remote app's key for a server of one's own, as its Pair; and what was typed goes once another screen took the glass. */
static void own_service(void)
{
    if (!lumilang_unloaded() && cap_mqtt_own_asked && cap_mqtt_own_asked()) own_show();
    if (s_own && !up()) own_drop();
}

void ui_server_service(void)
{
    offer_once();
    /* The remote screen's Pair, taken here and not inside its tap; left waiting while an update holds the glass. */
    if (!lumilang_unloaded() && cap_mqtt_join_asked && cap_mqtt_join_asked()) {
        show();
    }
    own_service();
    move_on();
    cap_mqtt_join_t join;
    int64_t read_us = s_shown_us + READ_LEAST_MS * 1000LL;
    if (s_closes_us > read_us && cap_mqtt_join_read && cap_mqtt_join_read(&join) && join.design) {
        s_closes_us = read_us;   /* the first design is here: the paired screen goes once it could be read */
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

/* The field's Enter and Back while a server of one's own is typed; an mqtt:// address typed for Home Assistant begins it. */
static bool own_verb(const char *verb, const char *text)
{
    bool type = !strcmp(verb, VERB_TYPE);
    if (type && !s_own && up() && text && (!strncasecmp(text, "mqtt://", 7) || !strncasecmp(text, "mqtts://", 8))) own_open();
    if (!s_own || (!type && strcmp(verb, VERB_BACK))) return false;
    if (type) own_take(text ? text : "");
    else own_back();
    return true;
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
    if (!strcmp(verb, VERB_OWN)) {
        return own_show();
    }
    if (own_verb(verb, text)) {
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
    draw(false);
    return true;
}
