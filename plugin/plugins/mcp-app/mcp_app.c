/* @req SEC-29. The MCP app: the code for an AI agent, the question before one gets in, who has access and until when,
 * what it may do, and the agent's screen itself. mcp-link does the work behind it; what a person decides here goes there only after
 * a press made on the panel itself. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cap_control.h"
#include "cap_mcp.h"
#include "cap_time.h"
#include "esp_timer.h"
#include "plug.h"

extern const char s_document[] asm("_binary_mcp_app_lumi_json_start");
extern const plug_api_t mcp_app_api;

/* The panel's language setting, such as `de`; an image without the setting speaks English. */
__attribute__((weak)) const char *plug_language(void);

#define PROMPT_DEAF_MS 1000     /* mcp_values.h's prompt_deaf_ms; test_mcp_link.py compares the two */
#define SCREEN_WAIT_MS 15000    /* how long an agent's screen waits for the app in use to be left */
#define OPENED_BY_HAND_MS 5000  /* the press that opened the app is no older */
#define IN_USE_MS 10000         /* a page somebody pressed on so lately is not taken away by an agent's screen */
#define STATE_MAX 1400
#define TICK_MS 200

enum { ENGLISH, GERMAN, LANGUAGES };
typedef const char *words_t[LANGUAGES];

typedef enum { PAGE_PAIRING, PAGE_ACCESS, PAGE_PERMISSIONS, PAGE_UNPAIR, PAGE_RENEW, PAGE_AGENT } page_t;

typedef struct {
    words_t title, text;
} said_t;

static const said_t PAIRING[] = {
    [CAP_MCP_PAGE_CLOSED] = {{"No code shown", "Kein Code zu sehen"},
                             {"With a code, an AI agent can show screens on this panel.", "Mit einem Code kann ein KI-Agent auf diesem Panel Ansichten zeigen."}},
    [CAP_MCP_ABSENT] = {{"Not available", "Nicht verfügbar"},
                        {"This version of the panel cannot connect to AI agents yet.", "Diese Version des Panels kann sich noch nicht mit KI-Agenten verbinden."}},
    [CAP_MCP_NO_TIME] = {{"No network yet", "Noch kein Netzwerk"},
                         {"The panel needs the network and the time before it can show a code.", "Das Panel braucht Netzwerk und Uhrzeit, bevor es einen Code zeigen kann."}},
    [CAP_MCP_REACHING] = {{"One moment", "Einen Moment"}, {"The panel is getting a code.", "Das Panel holt einen Code."}},
    [CAP_MCP_SERVICE_BUSY] = {{"The service is busy", "Der Dienst ist ausgelastet"},
                              {"The panel asks for a code again by itself.", "Das Panel fragt von selbst erneut nach einem Code."}},
    [CAP_MCP_CODE] = {{"Code for your AI agent", "Code für deinen KI-Agenten"}, {NULL, NULL}},
    [CAP_MCP_CHECKING] = {{"Checking the code", "Der Code wird geprüft"}, {NULL, NULL}},
    [CAP_MCP_ASKING] = {{"Allow this account?", "Zugriff erlauben?"}, {NULL, NULL}},
    [CAP_MCP_FINISHING] = {{"Connecting", "Wird verbunden"}, {"This takes a few seconds.", "Das dauert ein paar Sekunden."}},
    [CAP_MCP_PAIRED] = {{"Connected", "Verbunden"}, {"Your AI agent can now show screens here.", "Dein KI-Agent kann hier jetzt Ansichten zeigen."}},
    [CAP_MCP_REFUSED] = {{"Refused", "Abgelehnt"}, {"The agent did not get access.", "Der Agent hat keinen Zugriff bekommen."}},
    [CAP_MCP_TIMED_OUT] = {{"No answer in time", "Keine Antwort"},
                           {"Nobody answered, so the agent did not get access.", "Niemand hat geantwortet, der Agent hat keinen Zugriff bekommen."}},
    [CAP_MCP_FAILED] = {{"That did not work", "Das hat nicht geklappt"},
                        {"The connection was not finished. Please try a new code.", "Die Verbindung kam nicht zustande. Bitte versuche einen neuen Code."}},
    [CAP_MCP_TOO_MANY] = {{"Too many wrong codes", "Zu viele falsche Codes"},
                          {"Nobody got access. Ask for a new code when you need one.", "Niemand hat Zugriff bekommen. Hole einen neuen Code, wenn du einen brauchst."}},
};
/* In place of "No code shown" once an access ended here. */
static const said_t ENDED = {{"The access has ended", "Der Zugriff ist beendet"},
                             {"The AI agent can no longer show screens here. A new code gives access again.",
                              "Der KI-Agent kann hier keine Ansichten mehr zeigen. Ein neuer Code gibt wieder Zugriff."}};

/* In cap_mcp_permission()'s order; the first is the pairing's own. */
static const words_t PERMISSIONS[CAP_MCP_PERMISSIONS] = {
    {"Show screens", "Ansichten zeigen"}, {"Read the log", "Protokoll lesen"}, {"Search the network", "Netzwerk durchsuchen"},
    {"Send network requests", "Anfragen im Netzwerk senden"}, {"Search with Bluetooth", "Mit Bluetooth suchen"}, {"Run scripts", "Skripte ausführen"},
};

static const words_t REFUSE = {"Refuse", "Ablehnen"}, ALLOW = {"Allow", "Erlauben"}, BACK = {"Back", "Zurück"}, NEW_CODE = {"New code", "Neuer Code"},
                     UNPAIR = {"Unpair", "Trennen"}, NOT_NOW = {"Not now", "Nicht jetzt"}, RENEW = {"Extend", "Verlängern"},
                     DONE = {"Done", "Fertig"};

static page_t s_page;
static cap_mcp_view_t s_view;
static int64_t s_page_since;                    /* when the glass last changed to another question */
static uint32_t s_painted_hash;                 /* of the state on the glass */
static bool s_painted, s_agent_up, s_opened;

/* An agent's screen on its way to the glass, and the state its patches have made. */
static plug_doc_t *s_next, *s_state;
static uint32_t s_next_request;
static int64_t s_next_since;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static int language(void)
{
    const char *tag = plug_language ? plug_language() : NULL;
    return tag && !strncmp(tag, "de", 2) ? GERMAN : ENGLISH;
}

/* Nothing to choose on it but a new code. */
static bool ended(void)
{
    return s_view.ended && !s_view.live && s_view.page == CAP_MCP_PAGE_CLOSED;
}

static bool prompt_up(void)
{
    return s_page == PAGE_UNPAIR || s_page == PAGE_RENEW || s_page == PAGE_PERMISSIONS || (s_page == PAGE_PAIRING && s_view.page == CAP_MCP_ASKING);
}

/* True for a press a person made on the panel, and on a prompt only one that began a second after it appeared. */
static bool by_hand(void)
{
    uint32_t age;
    if (!cap_control_hand_press(&age)) {
        return false;
    }
    return !prompt_up() || (int64_t) age + PROMPT_DEAF_MS <= now_ms() - s_page_since;
}

/* --- the state of the document */

typedef struct {
    char text[STATE_MAX];
    size_t used;
} paper_t;

static void put(paper_t *paper, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void put(paper_t *paper, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int size = vsnprintf(paper->text + paper->used, sizeof paper->text - paper->used, format, arguments);
    va_end(arguments);
    paper->used += size > 0 && (size_t) size < sizeof paper->text - paper->used ? (size_t) size : 0;
}

static void keys(paper_t *paper, const words_t first, const char *first_verb, const words_t second, const char *second_verb)
{
    if (first) {
        put(paper, ",\"first\":\"%s\",\"first_verb\":\"%s\"", first[language()], first_verb);
    }
    if (second) {
        put(paper, ",\"second\":\"%s\",\"second_verb\":\"%s\"", second[language()], second_verb);
    }
}

/* The end as a person says it, in the panel's own zone. */
static void end_text(char *out, size_t size, int64_t until)
{
    static const char *const MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t when = (time_t) until;
    struct tm at;
    localtime_r(&when, &at);
    if (language() == GERMAN) {
        snprintf(out, size, "%d.%d. um %02d:%02d Uhr", at.tm_mday, at.tm_mon + 1, at.tm_hour, at.tm_min);
    } else {
        snprintf(out, size, "%02d:%02d on %d %s", at.tm_hour, at.tm_min, at.tm_mday, MONTHS[at.tm_mon]);
    }
}

static void paint_asking(paper_t *paper, bool german)
{
    if (s_view.replaced && s_view.account[0]) {
        put(paper, german ? ",\"text\":\"%s bekommt sieben Tage lang Zugriff. %s verliert ihn.\"" : ",\"text\":\"%s gets access for seven days. %s loses it.\"",
            s_view.asking, s_view.account);
    } else {
        put(paper, german ? ",\"text\":\"Der KI-Agent von %s möchte sieben Tage lang Ansichten auf diesem Panel zeigen.\""
                          : ",\"text\":\"The AI agent of %s wants to show screens on this panel for seven days.\"", s_view.asking);
    }
    keys(paper, REFUSE, "refuse", ALLOW, "allow");
}

/* The website asks its person first whether this is their panel, for up to 50 s. */
static void paint_checking(paper_t *paper, bool german)
{
    put(paper, german ? ",\"text\":\"Dieses Panel hat die Nummer %s. Mach dort weiter, wo du den Code eingegeben hast.\""
                      : ",\"text\":\"This is panel %s. Go on where you typed the code.\"", s_view.number);
}

static void paint_code(paper_t *paper, bool german)
{
    put(paper, ",\"short\":\"%s\",\"code\":\"%s\"", german ? "Code für KI" : "Code for AI", s_view.code);
    put(paper, german ? ",\"text\":\"Gilt noch %d:%02d.\\nEin neuer kommt in %d:%02d.\"" : ",\"text\":\"Valid for %d:%02d.\\nA new one comes in %d:%02d.\"",
        s_view.valid_s / 60, s_view.valid_s % 60, s_view.next_s / 60, s_view.next_s % 60);
    keys(paper, NEW_CODE, "code", s_view.live ? BACK : NULL, "access");
}

static void paint_pairing(paper_t *paper)
{
    const said_t *said = ended() ? &ENDED : &PAIRING[s_view.page];
    bool german = language() == GERMAN;
    put(paper, "\"title\":\"%s\"", said->title[language()]);
    if (said->text[ENGLISH]) {
        put(paper, ",\"text\":\"%s\"", said->text[language()]);
    }
    switch (s_view.page) {
    case CAP_MCP_CODE:
        paint_code(paper, german);
        break;
    case CAP_MCP_ASKING:
        paint_asking(paper, german);
        break;
    case CAP_MCP_PAIRED:
        keys(paper, DONE, "access", NULL, NULL);
        break;
    case CAP_MCP_PAGE_CLOSED:
    case CAP_MCP_REFUSED:
    case CAP_MCP_TIMED_OUT:
    case CAP_MCP_FAILED:
    case CAP_MCP_TOO_MANY:
        keys(paper, NEW_CODE, "code", s_view.live ? BACK : NULL, "access");
        break;
    case CAP_MCP_CHECKING:
        paint_checking(paper, german);
        /* fall through */
    default:
        if (s_view.live) {
            keys(paper, BACK, "access", NULL, NULL);
        }
        break;
    }
}

static void row(paper_t *paper, const words_t name, const char *value, bool on, const char *verb)
{
    put(paper, "%s{\"id\":\"%s\",\"name\":\"%s\",\"value\":\"%s\",\"on\":%d,\"verb\":\"%s\"}", paper->text[paper->used - 1] == '[' ? "" : ",", verb,
        name[language()], value, on, verb);
}

static void paint_access(paper_t *paper)
{
    static const words_t ROWS[] = {{"What it may do", "Was der Agent darf"}, {"7 more days", "7 Tage mehr"}, {"Another account", "Anderes Konto"}, {"Unpair", "Trennen"}};
    char end[40];
    bool german = language() == GERMAN;
    end_text(end, sizeof end, s_view.until);
    put(paper, "\"title\":\"%s\",\"text\":\"", s_view.account);
    if (s_view.refused) {
        put(paper, german ? "Der Dienst nimmt dieses Panel nicht an. Trenne es und verbinde es neu." : "The service does not accept this panel. Unpair it and connect it again.");
    } else {
        put(paper, german ? "Hat Zugriff bis zum %s." : "Has access until %s.", end);
    }
    put(paper, "\",\"listed\":1,\"rows\":[");
    row(paper, ROWS[0], "\uf054", false, "permissions");
    row(paper, ROWS[1], "\uf054", false, "more");
    row(paper, ROWS[2], "\uf054", false, "code");
    row(paper, ROWS[3], "\uf054", false, "unpair");
    put(paper, "]");
}

static void paint_permissions(paper_t *paper)
{
    static const words_t TITLE = {"What it may do", "Was der Agent darf"}, ON = {"On", "An"}, OFF = {"Off", "Aus"};
    static const words_t UNSAVED = {"This could not be stored. What is off here is off until the panel restarts.",
                                    "Das ließ sich nicht speichern. Was hier aus ist, ist bis zum Neustart des Panels aus."};
    put(paper, "\"title\":\"%s\",", TITLE[language()]);
    if (s_view.unsaved) {
        put(paper, "\"text\":\"%s\",", UNSAVED[language()]);
    }
    put(paper, "\"listed\":1,\"rows\":[");
    for (int permission = 1; permission < CAP_MCP_PERMISSIONS; permission++) {
        char verb[16];
        bool on = s_view.permissions >> permission & 1;
        snprintf(verb, sizeof verb, "may.%d", permission);
        row(paper, PERMISSIONS[permission], on ? ON[language()] : OFF[language()], on, verb);
    }
    put(paper, "]");
    keys(paper, BACK, "access", NULL, NULL);
}

static void paint_question(paper_t *paper)
{
    char end[40];
    bool german = language() == GERMAN;
    if (s_page == PAGE_UNPAIR) {
        put(paper, german ? "\"title\":\"Panel trennen?\",\"text\":\"%s verliert den Zugriff. Was der Agent hier gezeigt hat, wird gelöscht.\""
                          : "\"title\":\"Unpair this panel?\",\"text\":\"%s loses access. What the agent showed here is deleted.\"", s_view.account);
        keys(paper, BACK, "access", UNPAIR, "unpair.yes");
        return;
    }
    end_text(end, sizeof end, s_view.until);
    put(paper, german ? "\"title\":\"Zugriff verlängern?\",\"text\":\"%s hat Zugriff bis zum %s. Verlängern gibt sieben Tage ab jetzt.\"" : "\"title\":\"Keep the access?\",\"text\":\"%s has access until %s. Extending gives seven days from now.\"",
        s_view.account, end);
    keys(paper, NOT_NOW, "renew.no", RENEW, "renew.yes");
}

static uint32_t hash_of(const char *text)
{
    uint32_t hash = 2166136261u;
    while (*text) {
        hash = (hash ^ (unsigned char) *text++) * 16777619u;
    }
    return hash;
}

static void paint(void)
{
    paper_t *paper = malloc(sizeof *paper);
    if (!paper) {
        return;   /* the next tick paints */
    }
    paper->used = 0;
    put(paper, "{");
    switch (s_page) {
    case PAGE_PAIRING:
        paint_pairing(paper);
        break;
    case PAGE_ACCESS:
        paint_access(paper);
        break;
    case PAGE_PERMISSIONS:
        paint_permissions(paper);
        break;
    default:
        paint_question(paper);
        break;
    }
    put(paper, "}");
    uint32_t hash = hash_of(paper->text);
    if (!s_painted || hash != s_painted_hash) {
        s_painted = true;
        s_painted_hash = hash;
        plug_refresh(paper->text);
    }
    free(paper);
}

/* --- the pages */

/* A question, and a code somebody is about to use, are not to be covered by another app. */
static void hold(void)
{
    plug_hold_front(prompt_up() || (s_page == PAGE_PAIRING && s_view.page >= CAP_MCP_REACHING && s_view.page <= CAP_MCP_FINISHING));
}

static void page_show(page_t page)
{
    if (s_page == PAGE_AGENT && page != PAGE_AGENT) {
        cap_mcp_on_glass(false);
        s_agent_up = false;
        plug_doc_free(s_state);
        s_state = NULL;
    }
    if (s_page != page) {
        s_page = page;
        s_page_since = now_ms();
        s_painted = false;
    }
    hold();
    if (page != PAGE_AGENT) {
        paint();
    }
}

/* The page a person finds on opening the app. */
static page_t page_first(void)
{
    return s_view.renew ? PAGE_RENEW : s_view.live ? PAGE_ACCESS : PAGE_PAIRING;
}

static void screen_drop(const char *why)
{
    if (s_next) {
        cap_mcp_shown(s_next_request, why);
        plug_doc_free(s_next);
        s_next = NULL;
    }
}

/* The code's characters as strokes on a grid 4 wide and 6 high, "xy" a point: the large fonts hold digits alone. */
#define LETTERS "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
static const char *const STROKES[] = {
    "10 30 41 45 36 16 05 01 10", "11 20 26,16 36", "01 10 30 41 42 06 46", "01 10 30 41 42 33 13,33 44 45 36 16 05", "36 30 04 44",
    "40 00 03 33 44 45 36 16 05", "41 30 10 01 05 16 36 45 44 33 03", "00 40 41 16", "13 02 01 10 30 41 42 33 13 04 05 16 36 45 44 33",
    "05 16 36 45 41 30 10 01 02 13 43", "06 02 20 42 46,04 44", "03 33 42 41 30 00 06 36 45 44 33", "41 30 10 01 05 16 36 45", "00 06 26 44 42 20 00",
    "40 00 06 46,03 33", "40 00 06,03 33", "41 30 10 01 05 16 36 45 43 23", "00 06,40 46,03 43", "40 45 36 16 05", "00 06,40 04,13 46",
    "06 00 23 40 46", "06 00 46 40", "06 00 30 41 42 33 03", "10 30 41 45 36 16 05 01 10,24 46", "06 00 30 41 42 33 03,23 46",
    "41 30 10 01 02 13 33 44 45 36 16 05", "00 40,20 26", "00 26 40", "00 16 22 36 40", "00 46,40 06", "00 23 40,23 26", "00 40 06 46",
};
_Static_assert(sizeof STROKES / sizeof STROKES[0] == sizeof LETTERS - 1, "every character is drawn");

/* Four of them as `line` children, in a group 23 units wide and 7 high. The writer drops a comma before a bracket. */
static void letters_write(plug_doc_writer_t *writer, const char *code)
{
    for (int place = 0; place < 4 && code[place]; place++) {
        const char *letter = strchr(LETTERS, code[place]);
        bool start = true;
        for (const char *at = letter ? STROKES[letter - LETTERS] : ""; *at; at += at[2] ? 3 : 2) {
            int across = (at[0] - '0' + 6 * place) * 2 + 1, down = (at[1] - '0') * 2 + 1;
            if (start) {
                plug_doc_write(writer, "{\"type\":\"line\",\"class\":\"ink\",\"points\":[");
            }
            plug_doc_writef(writer, "[%d.%02d,%d.%02d],", across * 100 / 46, across * 10000 / 46 % 100, down * 100 / 14, down * 10000 / 14 % 100);
            start = at[2] != ' ';
            if (start) {
                plug_doc_write(writer, "]},");
            }
        }
    }
}

/* The app's document with the code written into its two groups, whose `children` are empty in the file. */
static const char *view_code(void)
{
    static const char EMPTY[] = "\"children\": []";
    plug_doc_writer_t *writer = plug_view_write_begin();
    const char *from = s_document;
    for (int half = 0; half < 2; half++) {
        const char *at = strstr(from, EMPTY);
        if (!at) {
            break;
        }
        at += sizeof EMPTY - 2;
        plug_doc_writef(writer, "%.*s", (int) (at - from), from);
        letters_write(writer, s_view.code + 4 * half);
        from = at;
    }
    plug_doc_write(writer, from);
    return plug_view_written(writer);
}

static const char *view(void)
{
    static char drawn_code[sizeof s_view.code];
    static bool ours;
    if (s_page == PAGE_AGENT) {
        ours = false;
        plug_doc_t *document = s_next;
        s_next = NULL;
        return document ? plug_view_parsed(document) : plug_view_on_glass() ? plug_view_keep : s_document;
    }
    bool code = s_page == PAGE_PAIRING && s_view.page == CAP_MCP_CODE;
    if (ours && plug_view_on_glass() && (!code || !strcmp(drawn_code, s_view.code))) {
        return plug_view_keep;
    }
    ours = true;
    snprintf(drawn_code, sizeof drawn_code, "%s", code ? s_view.code : "");
    return code ? view_code() : s_document;
}

static bool drawn(void)
{
    const char *report;
    return plug_render_result(&report) == ESP_OK;
}

/* The waiting document onto the glass: the renderer's own word is the answer. */
static void agent_show(void)
{
    uint32_t request = s_next_request;
    page_show(PAGE_AGENT);
    plug_doc_free(s_state);
    s_state = NULL;
    plug_refresh_doc(NULL);
    s_agent_up = drawn();
    cap_mcp_on_glass(s_agent_up);
    cap_mcp_shown(request, s_agent_up ? NULL : "document");
    if (!s_agent_up) {
        page_show(page_first());
    }
}

/* A new state is merged into the one before it; the glass takes a copy. */
static void agent_state(plug_doc_t *patch, uint32_t request)
{
    plug_doc_err_t error;
    plug_doc_t *merged = s_agent_up ? plug_doc_merge(s_state, patch, false, &error) : NULL;
    plug_doc_t *copy = merged && plug_doc_state_fits(merged) ? plug_doc_merge(merged, NULL, false, &error) : NULL;
    plug_doc_free(patch);
    if (!copy) {
        plug_doc_free(merged);
        cap_mcp_shown(request, s_agent_up ? "too_big" : "no_screen");
        return;
    }
    plug_doc_free(s_state);
    s_state = merged;
    plug_patch_doc(copy);
    cap_mcp_shown(request, drawn() ? NULL : "document");
}

static void mail_take(void)
{
    plug_doc_t *document;
    uint32_t request;
    switch (cap_mcp_mail(&document, &request)) {
    case CAP_MCP_SCREEN:
        screen_drop("busy");
        s_next = document;
        s_next_request = request;
        s_next_since = now_ms();
        break;
    case CAP_MCP_STATE:
        agent_state(document, request);
        break;
    case CAP_MCP_REMOVAL:
        plug_doc_free(s_next);
        s_next = NULL;
        if (s_page == PAGE_AGENT) {
            page_show(page_first());
        }
        break;
    case CAP_MCP_NOTHING:
        break;
    }
    if (s_next && now_ms() - s_next_since > SCREEN_WAIT_MS) {
        screen_drop("busy");   /* the panel is in use for something else */
    }
}

/* While another app is on the glass: an agent's screen and the question for more time ask for it. */
static void watch(void)
{
    cap_mcp_read(&s_view);
    mail_take();
    if (s_next || s_view.renew) {
        plug_front(NULL);
    }
}

static void page_open(void)
{
    uint32_t age;
    plug_every(TICK_MS);
    s_opened = true;
    s_page = page_first();
    if (s_page == PAGE_PAIRING && !s_next && !ended()) {
        cap_mcp_act(CAP_MCP_PAIR, cap_control_hand_press(&age) && age < OPENED_BY_HAND_MS);   /* the app was opened for a code */
        cap_mcp_read(&s_view);
    }
    s_page_since = now_ms();
}

/* No agent's screen covers a question, a code on its way to one, or the page a person is on the way to Unpair on. */
static bool agent_may_show(void)
{
    uint32_t age;
    bool in_use = s_page == PAGE_ACCESS && cap_control_hand_press(&age) && age < IN_USE_MS;
    return !in_use && !prompt_up() && (s_page != PAGE_PAIRING || s_view.page == CAP_MCP_PAIRED || s_view.page == CAP_MCP_PAGE_CLOSED);
}

static void tick(void)
{
    cap_mcp_page_t before = s_view.page;
    cap_mcp_read(&s_view);
    if (!s_opened) {
        if (!s_view.known) {
            plug_every(TICK_MS);
            return;
        }
        page_open();
    }
    mail_take();
    if (s_page == PAGE_PAIRING && s_view.page != before) {
        s_page_since = now_ms();
    }
    hold();
    bool own_page = s_page != PAGE_PAIRING && s_page != PAGE_AGENT;
    if (s_view.renew && s_page != PAGE_PAIRING && !prompt_up()) {
        page_show(PAGE_RENEW);
    } else if (own_page && !s_view.live) {
        page_show(PAGE_PAIRING);   /* the trust ended while its page was open */
    }
    if (s_next && agent_may_show()) {
        agent_show();
    } else if (s_page != PAGE_AGENT) {
        paint();
    }
}

static bool verb_is(const char *verb, const char *word)
{
    return !strcmp(verb, word);
}

static void access_event(const char *verb)
{
    if (verb_is(verb, "permissions")) {
        page_show(PAGE_PERMISSIONS);
    } else if (verb_is(verb, "more")) {
        page_show(PAGE_RENEW);
    } else if (verb_is(verb, "unpair")) {
        page_show(PAGE_UNPAIR);
    } else if (verb_is(verb, "code")) {
        cap_mcp_act(CAP_MCP_PAIR, 1);
        page_show(PAGE_PAIRING);
    }
}

static void pairing_event(const char *verb)
{
    if (s_view.page == CAP_MCP_ASKING) {
        if (verb_is(verb, "allow") || verb_is(verb, "refuse")) {
            cap_mcp_act(verb_is(verb, "allow") ? CAP_MCP_ALLOW : CAP_MCP_REFUSE, 0);
        }
    } else if (verb_is(verb, "code")) {
        cap_mcp_act(CAP_MCP_PAIR, 1);
    } else if (verb_is(verb, "access")) {
        cap_mcp_act(CAP_MCP_LEAVE, 0);
        page_show(s_view.live ? PAGE_ACCESS : PAGE_PAIRING);
    }
}

/* On the permissions, Unpair and renew pages: each takes its own verbs alone. */
static void question_event(const char *verb)
{
    if (s_page == PAGE_PERMISSIONS && !strncmp(verb, "may.", 4) && verb[4] > '0' && verb[4] < '0' + CAP_MCP_PERMISSIONS) {
        int permission = verb[4] - '0';
        cap_mcp_act(s_view.permissions >> permission & 1 ? CAP_MCP_WITHDRAW : CAP_MCP_GRANT, permission);
    } else if (s_page == PAGE_UNPAIR && verb_is(verb, "unpair.yes")) {
        cap_mcp_act(CAP_MCP_UNPAIR, 0);
    } else if (s_page == PAGE_RENEW && (verb_is(verb, "renew.yes") || verb_is(verb, "renew.no"))) {
        s_view.renew = false;
        cap_mcp_act(verb_is(verb, "renew.yes") ? CAP_MCP_RENEW : CAP_MCP_DECLINE, 0);
        page_show(PAGE_ACCESS);
    } else if (s_page != PAGE_RENEW && verb_is(verb, "access")) {
        page_show(PAGE_ACCESS);
    }
}

static void event(const char *verb)
{
    if (verb_is(verb, PLUG_VERB_BACK)) {
        if (s_page == PAGE_PERMISSIONS || s_page == PAGE_UNPAIR) {
            plug_back_consumed();
            page_show(PAGE_ACCESS);
        }
        return;
    }
    if (s_page == PAGE_AGENT && !verb_is(verb, CAP_MCP_MARK)) {
        cap_mcp_input(verb, NULL);   /* the agent's own document: its verb goes to the service and does nothing here */
        return;
    }
    if (!by_hand()) {
        return;
    }
    switch (s_page) {
    case PAGE_AGENT:
        page_show(s_view.live ? PAGE_ACCESS : PAGE_PAIRING);
        break;
    case PAGE_PAIRING:
        pairing_event(verb);
        break;
    case PAGE_ACCESS:
        access_event(verb);
        break;
    default:
        question_event(verb);
        break;
    }
}

/* The number a control of the agent's screen moved to, under the node's id. */
static void event_value(const char *verb, const char *from, double value)
{
    char text[32];
    if (s_page == PAGE_AGENT) {
        snprintf(text, sizeof text, "%.6g", value);
        cap_mcp_input(from && *from ? from : verb, text);
    } else {
        event(verb);
    }
}

static void stop(void)
{
    screen_drop("busy");
    cap_mcp_act(CAP_MCP_LEAVE, 0);
    cap_mcp_on_glass(false);
    s_agent_up = false;
    plug_doc_free(s_state);
    s_state = NULL;
    s_painted = s_opened = false;
    s_page = PAGE_PAIRING;
}

static esp_err_t init(void)
{
    plug_watch(watch);
    return ESP_OK;
}

const plug_api_t mcp_app_api = {.init = init, .view = view, .event = event, .event_value = event_value, .stop = stop, .tick = tick};
