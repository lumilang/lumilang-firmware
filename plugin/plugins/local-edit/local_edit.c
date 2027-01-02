/* Local editing: the panel's own web interface on the LAN, off until turned on here. A browser or a coding agent with the
 * code on the glass shows designs for a while and, after a press here, stores them; a stored plain document is shown by this
 * app, again after a restart, one with a script by python-host. Hazard: the HTTP handlers run on ESP-IDF's task, so they
 * reach all of this only through session_on_ui(). @req PLG-186 @req PLG-198 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_keep.h"
#include "cap_plugins.h"
#include "cap_tcp.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "local_edit.h"
#include "plug.h"


#define CODE_DIGITS     6
#define CODE_TRIES      5        /* wrong codes before a new one is drawn and the API rests */
#define CODE_REST_US    60000000 /* the rest: 5 guesses a minute, a 1 in 2 chance takes about 96 days */
#define LOG_ROOM        1024u   /* CAP_PYTHON_LOG_BYTES */
/* The view state, written by redraw() and sized from this very string. */
#define STATE_FORMAT    "{\"on\":%d,\"apps\":%d,\"address\":\"%s\",\"code\":\"%s\",\"shown\":\"%s\"}"

/* Linked where the image carries the python capability; NULL elsewhere. */
__attribute__((weak)) size_t cap_python_log(char *out, size_t room);
__attribute__((weak)) const char *cap_python_report(void);

/* Shown when the screen local_edit has no room to be read: what is on can still be turned off. */
static const char BARE_VIEW[] =
    "{\"lumilang\":1,\"id\":\"local_edit\",\"root\":{\"type\":\"button\",\"id\":\"local_toggle\",\"width\":\"fill\",\"height\":\"fill\","
    "\"text\":\"Local editing: {on == 0 ? 'turn on' : 'turn off'}\",\"on\":{\"tap\":{\"emit\":\"local.toggle\"}}}}";

static bool s_on;                          /* turned on: kept as `on`, so it is served again after a restart */
static bool s_failed;                      /* turned on, but the server did not start: no address, no code */
static enum { DOWN, UP, ENDING } s_server; /* follows s_on; its end is waited for on the worker */
static int s_ended;                        /* set by the worker */
static char s_code[CODE_DIGITS + 1];
static unsigned s_misses;
static int64_t s_rest_until;               /* esp_timer microseconds; the API answers nothing before it */
static char s_shown[CAP_PLUGINS_ID_LEN];   /* what show opened: kept as `shown`, reopened at boot */
static char s_address[16];
/* STATE_FORMAT with the longest address, code and id it can carry: every conversion gives back its own two
 * characters, and each %d prints one. */
static char s_state[sizeof STATE_FORMAT - 5 * 2 + 2 + 1   /* the gap in the code */
                    + (sizeof s_address - 1) + (sizeof s_code - 1) + (sizeof s_shown - 1)];
static bool s_painted;                     /* the view's state is drawn; cleared to draw it again */
static bool s_front;                       /* this app is the active one */
static bool s_drawing;                     /* redraw() is asking view(): its state is on the way, no tick need follow */
static bool s_own_view = true;             /* the page is this plugin's own, not a lent document (plug.h own_view) */
static const uint8_t *s_lent;              /* a stored document on loan from the runtime, mapped, not copied */
static size_t s_lent_bytes;

static void draw_code(void)
{
    for (int digit = 0; digit < CODE_DIGITS; digit++) s_code[digit] = (char) ('0' + esp_random() % 10);
    s_code[CODE_DIGITS] = '\0';
    s_misses = 0;
}

bool local_edit_resting(void) { return esp_timer_get_time() < s_rest_until; }

bool local_edit_code_ok(const char *code)
{
    if (code != NULL && strlen(code) == CODE_DIGITS && !strcmp(code, s_code)) {
        draw_code();   /* one code, one connection */
        __atomic_store_n(&s_painted, false, __ATOMIC_RELEASE);
        return true;
    }
    if (++s_misses >= CODE_TRIES) {
        draw_code();
        s_rest_until = esp_timer_get_time() + CODE_REST_US;
        __atomic_store_n(&s_painted, false, __ATOMIC_RELEASE);   /* the glass shows the new code at the next tick */
    }
    return false;
}

bool local_edit_on(void) { return __atomic_load_n(&s_on, __ATOMIC_RELAXED); }
const char *local_edit_code(void) { return s_code; }

bool local_edit_in_front(void) { return s_front && !s_lent; }

bool local_edit_python(void) { return cap_python_log != NULL; }

/* The script's printed lines and its last report. */
char *local_edit_script_log(void)
{
    if (!cap_python_log) return NULL;
    const char *report = cap_python_report ? cap_python_report() : "";
    size_t room = LOG_ROOM + 2 + strlen(report);
    char *log = malloc(room);
    if (!log) return NULL;
    size_t length = cap_python_log(log, LOG_ROOM + 1);
    snprintf(log + length, room - length, "%s%s", length && report[0] ? "\n" : "", report);
    log_mask(log);
    return log;
}

/* python-host's own test (is_python_app): an object, after any white space, that names "script". */
bool local_edit_has_script(const uint8_t *bytes, size_t length)
{
    static const char KEY[] = "\"script\"";
    for (size_t probe = 0; probe + sizeof KEY - 1 <= length; probe++)
        if (!memcmp(bytes + probe, KEY, sizeof KEY - 1)) return true;
    return false;
}

static bool is_object(const uint8_t *bytes, size_t length)
{
    if (length > 2 && bytes[0] == 0x1f && bytes[1] == 0x8b) return true;   /* gzip: what it holds shows as it is read */
    size_t at = 0;
    while (at < length && (bytes[at] == ' ' || bytes[at] == '\n' || bytes[at] == '\r' || bytes[at] == '\t')) at++;
    return at < length && bytes[at] == '{';
}

static void keep_shown(const char *id)
{
    snprintf(s_shown, sizeof s_shown, "%s", id);
    if (id[0]) cap_keep_set(CAP_KEEP_ID, "shown", id);
    else cap_keep_erase(CAP_KEEP_ID, "shown");
}

static bool s_resumed;

bool local_edit_show(const char *id, bool keep)
{
    s_resumed = true;   /* the caller decides now, not what was kept */
    plug_home();        /* ends a loan first: the runtime lends one stored entry at a time */
    bool opened = plug_open(id) != NULL;
    if (keep) keep_shown(opened ? id : "");
    return opened;
}

void local_edit_forget(const char *id)
{
    if (!strcmp(id, plug_loan_id())) plug_home();   /* storage keeps what is being read */
    if (!strcmp(id, s_shown)) keep_shown("");
}

/* Once after boot, the kept entry: opened when this app has the front or may take it. */
static void resume(bool front)
{
    if (s_resumed || !s_shown[0] || !front) return;
    s_resumed = true;
    if (!plug_open(s_shown)) keep_shown("");
}

/* The link, on the worker: Wi-Fi is up already on a board; the emulator's link comes up only when something asks. */
static void link_up(void *unused)
{
    (void) unused;
    cap_tcp_up();
}

static void end_server(void *unused)
{
    (void) unused;
    local_edit_serve_end();
    __atomic_store_n(&s_ended, 1, __ATOMIC_RELEASE);
}

/* Each pass: the server and the log as s_on wants them. */
static void serve_follow(void)
{
    if (s_server == ENDING && __atomic_load_n(&s_ended, __ATOMIC_ACQUIRE)) s_server = DOWN;
    if (s_server == UP && !s_on) {
        s_ended = 0;
        if (plug_submit(end_server, NULL)) s_server = ENDING;   /* else the worker is busy: the next pass asks again */
    } else if (s_server == DOWN && s_on && !s_failed) {
        log_keep(true);
        s_failed = !local_edit_serve();
        if (!s_failed) s_server = UP;
        __atomic_store_n(&s_painted, false, __ATOMIC_RELEASE);
        plug_submit(link_up, NULL);
    }
}

/* Out of the front (UI task): what the server asks, and the kept entry once the front is free. */
static void watch(void)
{
    s_front = false;
    serve_follow();
    session_service();
    const char *held_by = NULL;
    resume(!s_resumed && s_shown[0] && plug_front(&held_by));
}

static void set_on(bool on)
{
    __atomic_store_n(&s_on, on, __ATOMIC_RELAXED);   /* the server's task looks at it while a body comes */
    s_failed = false;
    cap_keep_set(CAP_KEEP_ID, "on", on ? "1" : "0");
    if (on) draw_code();
    else session_end_all();
    if (!on) log_keep(false);
    serve_follow();
}

static esp_err_t init(void)
{
    char kept[CAP_PLUGINS_ID_LEN] = "";
    s_on = cap_keep_get(CAP_KEEP_ID, "on", kept, sizeof kept) == ESP_OK && !strcmp(kept, "1");
    if (cap_keep_get(CAP_KEEP_ID, "shown", kept, sizeof kept) == ESP_OK) snprintf(s_shown, sizeof s_shown, "%s", kept);
    draw_code();
    serve_follow();
    plug_watch(watch);
    return ESP_OK;
}

static const char *view(void)
{
    s_front = true;
    plug_doc_reader_t *reader = plug_view_read_begin();
    if (!s_lent) {
        if (!s_drawing) s_painted = false;
        plug_builtin("local_edit", plug_doc_sink, reader);
        const char *own = plug_view_read(reader);
        return own ? own : BARE_VIEW;
    }
    plug_stored(s_lent, s_lent_bytes, plug_doc_sink, reader);   /* parsed from mapped flash as it is read; cut short, the parse says so */
    return plug_view_read(reader);
}

static void redraw(void)
{
    s_painted = true;
    local_edit_address(s_address, sizeof s_address);
    int shown = !s_on ? 0 : s_failed ? 3 : s_server != UP ? 4 : s_address[0] ? 1 : 2;   /* off, did not start, not yet, ready, no network */
    char code[sizeof s_code + 1] = "";
    if (shown == 1) snprintf(code, sizeof code, "%.3s %s", s_code, s_code + 3);   /* two groups; the page drops the gap */
    snprintf(s_state, sizeof s_state, STATE_FORMAT, shown, cap_python_log != NULL, s_address, code, s_shown);
    s_drawing = true;
    plug_refresh(s_state);
    s_drawing = false;
}

/* The network came, went or gave another address since the last drawing: the glass names only one that answers. */
static bool address_moved(void)
{
    char address[sizeof s_address];
    local_edit_address(address, sizeof address);
    return strcmp(address, s_address) != 0;
}

static void event(const char *verb)
{
    if (session_verb(verb)) return;
    if (s_lent) session_event(verb, "", NULL, false);
    if (!s_lent && !strcmp(verb, "local.toggle")) {
        set_on(!s_on);
        redraw();
    } else if (!s_lent && !strcmp(verb, "local.again") && s_on) {
        s_failed = false;
        serve_follow();
        redraw();
    }
}

static void event_value(const char *verb, const char *from, double value)
{
    char number[32];
    snprintf(number, sizeof number, "%g", value);
    session_event(verb, from, number, false);
}

/* A password's text goes nowhere: not into the events either. */
static void event_text(const char *verb, const char *from, const char *text, bool secret)
{
    char said[44] = "\"";
    bool cut = !secret && plug_escape(said + 1, sizeof said - 2, text) < strlen(text);
    strcat(said, "\"");
    session_event(verb, from, secret ? NULL : said, cut);
}

static void tick(void)
{
    s_front = true;
    serve_follow();
    session_service();
    resume(true);
    if (!s_lent && (!__atomic_load_n(&s_painted, __ATOMIC_ACQUIRE) || (s_on && address_moved()))) redraw();
}

static void stop(void) { s_front = false; }

/* plug.h's reload(): a stored plain document is lent here; NULL gives it back. */
static esp_err_t reload(const uint8_t *bytes, size_t length)
{
    if (bytes == NULL) {
        s_lent = NULL;
        s_own_view = true;
        return ESP_OK;
    }
    if (length == 0 || length > LOCAL_EDIT_MAX || !is_object(bytes, length) || local_edit_has_script(bytes, length)) return ESP_ERR_NOT_SUPPORTED;
    s_lent = bytes;
    s_own_view = false;
    s_lent_bytes = length;
    return ESP_OK;
}

/* Install of a lent document changes the view to the lender's: not this plugin's own. */
static const char *const hand_verbs[] = { "local.toggle", "local.again", NULL };

/* A script runs in python-host alone, which the person is asked about: whatever form it came in, none runs here. @req PLG-198 */
static bool script_barred(void) { return true; }

const plug_api_t local_edit_api = {
    .script_barred = script_barred,
    .hand_verbs = hand_verbs, .own_view = &s_own_view,
    .init = init, .view = view, .event = event, .event_value = event_value, .event_text = event_text, .tick = tick, .stop = stop, .reload = reload,
};
