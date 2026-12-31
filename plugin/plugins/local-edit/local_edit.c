/* Local editing: the panel's own web page on the LAN, off until turned on here. A browser with the code on the glass stores
 * screens and Python apps in plugin storage and shows one, again after a restart; a stored plain document is shown by
 * this app, one with a script by python-host. Hazard: the HTTP handlers run on ESP-IDF's task, so they reach the UI
 * only through the one-slot mailbox below. @req PLG-186 */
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
#define DOCUMENT_MAX    65536u   /* python-host's bound: a script and the scene it draws */
#define LOG_ROOM        1024u
/* The view state, written by redraw() and sized from this very string. */
#define STATE_FORMAT    "{\"on\":%d,\"apps\":%d,\"address\":\"%s\",\"code\":\"%s\",\"shown\":\"%s\"}"

/* Linked where the image carries the python capability; NULL elsewhere. */
__attribute__((weak)) size_t cap_python_log(char *out, size_t room);
__attribute__((weak)) const char *cap_python_report(void);

/* Shown when the screen local_edit has no room to inflate: what is on can still be turned off. */
static const char BARE_VIEW[] =
    "{\"lumilang\":1,\"id\":\"local_edit\",\"root\":{\"type\":\"button\",\"id\":\"local_toggle\",\"width\":\"fill\",\"height\":\"fill\","
    "\"text\":\"Local editing: {on == 0 ? 'turn on' : 'turn off'}\",\"on\":{\"tap\":{\"emit\":\"local.toggle\"}}}}";

static bool s_on;                          /* turned on: kept as `on`, so it is served again after a restart */
static bool s_failed;                      /* turned on, but the server did not start: no address, no code */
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
static bool s_drawing;                     /* redraw() is asking view(): its state is on the way, no tick need follow */
static bool s_own_view = true;             /* the page is this plugin's own, not a lent document (plug.h own_view) */
static const uint8_t *s_lent;              /* a stored document on loan from the runtime, mapped, not copied */
static size_t s_lent_bytes;

/* A show or stop from the server's task: it fills `id` and `verb`, then publishes `ready`; the UI task takes it. */
static struct {
    char id[CAP_PLUGINS_ID_LEN];
    int  verb;
    int  ready;
} s_ask;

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
        s_misses = 0;
        return true;
    }
    if (++s_misses >= CODE_TRIES) {
        draw_code();
        s_rest_until = esp_timer_get_time() + CODE_REST_US;
        __atomic_store_n(&s_painted, false, __ATOMIC_RELEASE);   /* the glass shows the new code at the next tick */
    }
    return false;
}

bool local_edit_on(void) { return s_on; }
const char *local_edit_code(void) { return s_code; }

bool local_edit_ask(local_edit_verb_t verb, const char *id)
{
    if (__atomic_load_n(&s_ask.ready, __ATOMIC_ACQUIRE)) return false;
    snprintf(s_ask.id, sizeof s_ask.id, "%s", id ? id : "");
    s_ask.verb = verb;
    __atomic_store_n(&s_ask.ready, 1, __ATOMIC_RELEASE);
    return true;
}

/* `text` as the inside of a JSON string into `out`; returns the bytes written, stopping short rather than cutting an escape. */
size_t local_edit_json_text(char *out, size_t room, const char *text, size_t length)
{
    size_t used = 0;
    if (room) out[0] = '\0';
    for (size_t index = 0; index < length && used + 7 < room; index++) {
        unsigned char character = (unsigned char) text[index];
        used += character == '"' || character == '\\' ? (size_t) snprintf(out + used, room - used, "\\%c", character)
              : character < 0x20                      ? (size_t) snprintf(out + used, room - used, "\\u%04x", character)
                                                      : (out[used] = (char) character, out[used + 1] = '\0', 1);
    }
    return used;
}

/* The script's printed lines and its last report, as the inside of a JSON string. */
static size_t script_log(char *out, size_t room)
{
    char log[LOG_ROOM];
    size_t log_length = cap_python_log ? cap_python_log(log, sizeof log) : 0;
    const char *report = cap_python_report ? cap_python_report() : "";
    if (report[0] && log_length + strlen(report) + 2 < sizeof log)
        log_length += (size_t) snprintf(log + log_length, sizeof log - log_length, "%s%s", log_length ? "\n" : "", report);
    return local_edit_json_text(out, room, log, log_length);
}

/* The status as JSON into `out`: on, shown, python, the stored files and the script's log. */
size_t local_edit_status(char *out, size_t room)
{
    cap_plugins_entry_t entries[CAP_PLUGINS_MAX];
    size_t count = cap_plugins_installed(entries, CAP_PLUGINS_MAX), used;
    used = (size_t) snprintf(out, room, "{\"on\":%s,\"shown\":\"%s\",\"python\":%s,\"files\":[", s_on ? "true" : "false",
                             s_shown, cap_python_log ? "true" : "false");
    for (size_t index = 0; index < count && index < CAP_PLUGINS_MAX && used < room; index++)
        used += (size_t) snprintf(out + used, room - used, "%s{\"id\":\"%s\",\"bytes\":%u}", index ? "," : "",
                                  entries[index].id, (unsigned) entries[index].length);
    if (used < room) used += (size_t) snprintf(out + used, room - used, "],\"log\":\"");
    if (used + 2 < room) used += script_log(out + used, room - used - 2);   /* two bytes stay for the end */
    if (used + 2 < room) used += (size_t) snprintf(out + used, room - used, "\"}");
    return used < room ? used : room - 1;
}

/* python-host's own test (is_python_app): an object, after any white space, that names "script". */
static bool has_script(const uint8_t *bytes, size_t length)
{
    static const char KEY[] = "\"script\"";
    for (size_t probe = 0; probe + sizeof KEY - 1 <= length; probe++)
        if (!memcmp(bytes + probe, KEY, sizeof KEY - 1)) return true;
    return false;
}

static bool is_object(const uint8_t *bytes, size_t length)
{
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

/* The mailbox, on the UI task: show opens the stored entry (its host is whichever app takes its bytes), stop goes home. */
static void take_ask(void)
{
    if (!__atomic_load_n(&s_ask.ready, __ATOMIC_ACQUIRE)) return;
    char id[sizeof s_ask.id];
    memcpy(id, s_ask.id, sizeof id);
    local_edit_verb_t verb = (local_edit_verb_t) s_ask.verb;
    __atomic_store_n(&s_ask.ready, 0, __ATOMIC_RELEASE);
    s_resumed = true;   /* the page decides now, not what was kept */
    const plug_entry_t *home = plug_home();
    if (home) plug_open(home->id);   /* ends a loan first: the runtime lends one stored entry at a time */
    keep_shown(verb == LOCAL_EDIT_SHOW && plug_open(id) ? id : "");
}

/* Once after boot, the kept entry: opened when this app has the front or may take it. */
static void resume(bool front)
{
    if (s_resumed || !s_shown[0] || !front) return;
    s_resumed = true;
    if (!plug_open(s_shown)) keep_shown("");
}

/* Out of the front (UI task): asks from the page, and the kept entry once the front is free. */
static void watch(void)
{
    take_ask();
    const char *held_by = NULL;
    resume(!s_resumed && s_shown[0] && plug_front(&held_by));
}

/* The link, on the worker: Wi-Fi is up already on a board; the emulator's link comes up only when something asks. */
static void link_up(void *unused)
{
    (void) unused;
    cap_tcp_up();
}

static void serve(bool on)
{
    s_failed = !local_edit_serve(on);
    if (on) plug_submit(link_up, NULL);
}

static void set_on(bool on)
{
    s_on = on;
    cap_keep_set(CAP_KEEP_ID, "on", on ? "1" : "0");
    if (on) draw_code();
    serve(on);
}

static esp_err_t init(void)
{
    char kept[CAP_PLUGINS_ID_LEN] = "";
    s_on = cap_keep_get(CAP_KEEP_ID, "on", kept, sizeof kept) == ESP_OK && !strcmp(kept, "1");
    if (cap_keep_get(CAP_KEEP_ID, "shown", kept, sizeof kept) == ESP_OK) snprintf(s_shown, sizeof s_shown, "%s", kept);
    draw_code();
    if (s_on) serve(true);
    plug_watch(watch);
    return ESP_OK;
}

static const char *view(void)
{
    char *own = s_lent ? NULL : plug_builtin("local_edit");
    if (!s_lent) {
        if (!s_drawing) s_painted = false;
        if (!own) return BARE_VIEW;
    }
    plug_doc_reader_t *reader = plug_view_read_begin();   /* a stored document is parsed where it lies, in mapped flash */
    plug_doc_read(reader, own ? own : (const char *) s_lent, own ? strlen(own) : s_lent_bytes);
    free(own);
    return plug_view_read(reader);
}

static void redraw(void)
{
    s_painted = true;
    local_edit_address(s_address, sizeof s_address);
    int shown = !s_on ? 0 : s_failed ? 3 : s_address[0] ? 1 : 2;   /* off, ready, no network, did not start */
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
    if (!s_lent && !strcmp(verb, "local.toggle")) {
        set_on(!s_on);
        redraw();
    } else if (!s_lent && !strcmp(verb, "local.again") && s_on) {
        serve(true);
        redraw();
    }
}

static void tick(void)
{
    take_ask();
    resume(true);
    if (!s_lent && (!__atomic_load_n(&s_painted, __ATOMIC_ACQUIRE) || (s_on && address_moved()))) redraw();
}

static void stop(void) {}

/* plug.h's reload(): a stored plain document is lent here; NULL gives it back. */
static esp_err_t reload(const uint8_t *bytes, size_t length)
{
    if (bytes == NULL) {
        s_lent = NULL;
        s_own_view = true;
        return ESP_OK;
    }
    if (length == 0 || length > DOCUMENT_MAX || !is_object(bytes, length) || has_script(bytes, length)) return ESP_ERR_NOT_SUPPORTED;
    s_lent = bytes;
    s_own_view = false;
    s_lent_bytes = length;
    return ESP_OK;
}

/* Install of a lent document changes the view to the lender's: not this plugin's own. */
static const char *const hand_verbs[] = { "local.toggle", "local.again", NULL };

const plug_api_t local_edit_api = {
    .hand_verbs = hand_verbs, .own_view = &s_own_view,
    .init = init, .view = view, .event = event, .tick = tick, .stop = stop, .reload = reload,
};
