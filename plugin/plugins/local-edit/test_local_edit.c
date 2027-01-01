/* @req PLG-186 @req PLG-198
 * Local editing on the host: the routes a browser calls, the code on the glass, the origin rule, a trial, the
 * questions and the host of a stored document, with the `plugins` capability's double behind them and no socket.
 *
 *     python3 plugin/host/harness.py test local-edit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "fakes.h"
#include "hostplug.h"
#include "local_edit.h"

typedef struct {
    const char *text;
    size_t at;
} body_t;

static int pull_body(void *context, void *out, size_t room)
{
    body_t *body = context;
    size_t left = strlen(body->text) - body->at, piece = left < room ? left : room;
    memcpy(out, body->text + body->at, piece);
    body->at += piece;
    return (int) piece;
}

/* The sheet as the firmware would draw it. */
static char s_sheet[300];
static bool keep_sheet(const char *name, const char *state) { return (void) name, snprintf(s_sheet, sizeof s_sheet, "%s", state ? state : ""), true; }

extern int local_edit_host_ends;
static cap_plugins_pull_t s_pull = pull_body;
static char s_reply[32768];
static size_t s_reply_length;
static char s_token[LOCAL_EDIT_TOKEN];

typedef struct { const char *origin, *host, *code, *accept, *since; void (*between)(void); bool allowed, broken; char head[56]; } from_t;

static void take_piece(const char *text, size_t length)
{
    if (s_reply_length + length >= sizeof s_reply) return;
    memcpy(s_reply + s_reply_length, text, length);
    s_reply_length += length;
    s_reply[s_reply_length] = '\0';
}

/* One request with the token held; the reply's text in s_reply, its status returned. */
static int request_from(const char *method, const char *path, const char *id, const char *text, from_t *from)
{
    body_t body = { text ? text : "", 0 };
    char said[LOCAL_EDIT_ANSWER] = "";   /* and no answer needs more at once */
    local_edit_call_t call = { .method = method, .path = path, .id = id, .token = s_token, .code = from->code ? from->code : "",
                                   .origin = from->origin ? from->origin : "", .host = from->host ? from->host : "10.0.2.15",
                                   .accept = from->accept ? from->accept : "*/*", .since = from->since ? from->since : "", .seconds = -1, .out = said,
                                   .bytes = (uint32_t) strlen(body.text), .pull = s_pull, .context = &body };
    s_reply_length = 0;
    s_reply[0] = '\0';
    local_edit_route(&call);
    bool pieces = call.more != NULL;
    if (!pieces) take_piece(said, call.length);
    while (local_edit_more(&call)) {
        take_piece(said, call.length);
        if (from->between) from->between();   /* what the panel does while a slow reader takes it */
    }
    free(call.held);
    from->broken = call.broken;
    snprintf(from->head, sizeof from->head, "%s", call.head);
    hp_check(pieces || s_reply_length == call.length, "%s arrives whole", path);
    from->allowed = call.allowed_site;
    return call.status;
}

static int request(const char *method, const char *path, const char *id, const char *text)
{
    from_t nobody = { 0 };
    return request_from(method, path, id, text, &nobody);
}

static int connect_with(const char *code)
{
    from_t person = { .code = code };
    int status = request_from("POST", "/api/connect", "", "", &person);
    const char *token = strstr(s_reply, "\"token\":\"");
    if (token) snprintf(s_token, sizeof s_token, "%.32s", token + 9);
    return status;
}

static void says(const char *part, const char *what)
{
    request("GET", "/api/status", "", NULL);
    hp_check(strstr(s_reply, part) != NULL, "%s: %s", what, s_reply);
}

/* The plugin storage's double as the runtime's store: what was put last is lent. */
static const uint8_t *take_put(const char *id, size_t *length, char *why, size_t why_size)
{
    (void) id, (void) why, (void) why_size;
    *length = strlen(fake_plugins_put_text());
    return (const uint8_t *) fake_plugins_put_text();
}
static void give_put(const plug_entry_t *host) { if (host) host->api->reload(NULL, 0); }
static const plug_store_t STORE = { .take = take_put, .give = give_put };

/* A hand's: it has seen the question for a moment. */
static void press_keep(void)
{
    hp_advance_ms(1300);
    hp_emit(PLUG_VERB_OVER "keep");
    for (int pass = 0; pass < 4; pass++) {
        hp_pump();
        hp_tick();
    }
}

static const char DOCUMENT[] = "{\"lumilang\":1,\"id\":\"hello\",\"root\":{\"type\":\"label\",\"id\":\"hi\",\"text\":\"Hello\"}}";

/* Worker jobs and the passes that see their result. */
static void settle(void)
{
    for (int pass = 0; pass < 4; pass++) {
        hp_pump();
        hp_tick();
    }
}

static void the_code_opens_one_connection(void)
{
    hp_eq_int(request("GET", "/", "", NULL), 200, "what a program reads first needs no code");
    hp_check(strstr(s_reply, "\"display\":{") && strstr(s_reply, "http://10.0.2.15/agents.md"), "it has this panel's size and where to go on: %s", s_reply);
    request("GET", "/agents.md", "", NULL);
    hp_eq_str(s_reply, "the guide", "which is the guide");
    from_t browser = { .accept = "text/html,*/*" };
    hp_eq_int(request_from("GET", "/", "", NULL, &browser), 200, "the page for people needs none either");
    hp_check(strstr(s_reply, "<!doctype html>") != NULL, "a browser gets HTML");
    hp_eq_int(request("GET", "/api/status", "", NULL), 401, "the status needs a connection");
    char code[8];
    snprintf(code, sizeof code, "%s", local_edit_code());
    hp_eq_int(connect_with(code), 200, "the code opens one");
    hp_check(strcmp(code, local_edit_code()) != 0, "the code is used up");
    hp_eq_int(request("GET", "/api/status", "", NULL), 200, "the token works");
    hp_eq_int(request("POST", "/api/disconnect", "", NULL), 200, "it can be given back");
    hp_eq_int(request("GET", "/api/status", "", NULL), 401, "and then opens nothing");
    connect_with(local_edit_code());
    hp_open("local-edit");
    hp_emit(PLUG_VERB_OVER "end");
    hp_eq_int(request("GET", "/api/status", "", NULL), 401, "the panel's Disconnect ends it");
}

static void five_wrong_codes_draw_a_new_one(void)
{
    char before[8];
    snprintf(before, sizeof before, "%s", local_edit_code());
    for (int attempt = 0; attempt < 5; attempt++) hp_eq_int(connect_with("000000x"), 401, "a wrong code");
    hp_check(strcmp(before, local_edit_code()) != 0, "the code after five misses is new");
    hp_eq_int(connect_with(local_edit_code()), 429, "for a minute even the right code is refused");
    hp_advance_ms(61000);
    hp_eq_int(connect_with(before), 401, "the old code no longer opens it");
    hp_eq_int(connect_with(local_edit_code()), 200, "the new one does");
}

static void another_site_is_refused_and_the_allowed_one_is_answered(void)
{
    from_t evil = { .origin = "https://evil.example" }, named = { .host = "panel.evil.example" }, like = { .host = "localhost.evil.example", .origin = "http://localhost.evil.example" }, site = { .origin = "https://lumilang.ai" },
           own = { .origin = "http://10.0.2.15" };
    hp_eq_int(request_from("POST", "/api/stop", "", "", &evil), 403, "another site's request is refused, token or not");
    hp_eq_int(request_from("GET", "/api/status", "", NULL, &named), 403, "so is one to a name somebody pointed at the panel");
    hp_eq_int(request_from("GET", "/api/status", "", NULL, &like), 403, "also to one that only begins as this computer's");
    hp_eq_int(request_from("OPTIONS", "/api/try", "", NULL, &site), 204, "a preflight");
    hp_check(site.allowed, "the allowed site is answered by name");
    hp_eq_int(request_from("GET", "/api/status", "", NULL, &own), 200, "the panel's own page");
    hp_check(!own.allowed, "the panel's own page needs no CORS header");
    hp_eq_int(request("GET", "/api/stop", "", NULL), 405, "no GET changes anything");
}

static void a_trial_stores_nothing_and_ends(void)
{
    hp_open("local-edit");
    if (!local_edit_on()) hp_emit("local.toggle");
    hp_home();
    hp_eq_int(request("POST", "/api/check", "", "{\"lumilang\":1,}"), 422, "a fault is found");
    hp_eq_int(request("POST", "/api/check", "", DOCUMENT), 200, "a design is read");
    hp_eq_str(fake_plugins_put_text(), "", "a check stores nothing");
    hp_eq_int(request("POST", "/api/try", "a\"b", DOCUMENT), 400, "a name that would break the sheet is refused");
    hp_eq_int(request("POST", "/api/try", ".hidden", DOCUMENT), 400, "so is one nobody would see listed");
    hp_eq_int(request("POST", "/api/try", "local-edit", DOCUMENT), 409, "nor does it take the name of an app of this panel");
    hp_eq_int(request("POST", "/api/try", "hello", "LBDL{}"), 422, "a bundle is refused: what it holds does not show");
    hp_eq_int(request("POST", "/api/try", "hello", DOCUMENT), 200, "a design goes on trial");
    hp_check(plug_script_barred(), "and runs no script, however it was written into it");
    hp_eq_str(plug_loan_id(), LOCAL_EDIT_TRIAL, "it is on the glass");
    says("\"files\":[]", "no stored design is listed");
    hp_emit("lamp.on");
    says("\"event\":\"lamp.on\"", "what it sends is read");
    hp_advance_ms(301000);
    settle();
    hp_eq_str(plug_loan_id(), "", "after its time it is gone");
    hp_eq_str(fake_plugins_last_remove(), LOCAL_EDIT_TRIAL, "from storage too");
}

static void keeping_takes_a_press(void)
{
    hp_eq_int(request("POST", "/api/publish", "hello", ""), 409, "nothing to keep without a trial");
    hp_advance_ms(7000);
    settle();
    request("POST", "/api/try", "hello", DOCUMENT);
    settle();
    hp_emit(PLUG_VERB_OVER "keep");
    settle();
    says("\"files\":[]", "nor one the sheet itself came up under");
    hp_eq_int(request("POST", "/api/publish", "local-edit", ""), 409, "the name of an app of this panel is refused");
    hp_eq_int(request("POST", "/api/publish", ".trial", ""), 400, "a hidden name is refused");
    hp_eq_int(request("POST", "/api/publish", "hello", ""), 202, "the person is asked");
    settle();
    says("\"answer\":\"waiting\"", "nothing happens without them");
    hp_eq_int(request("POST", "/api/try", "other", DOCUMENT), 409, "what they are asked about stays");
    hp_emit(PLUG_VERB_OVER "no");
    says("\"answer\":\"refused\"", "No is an answer");
    hp_eq_int(request("POST", "/api/publish", "hello", ""), 429, "which a program may not ask away at once");
    hp_advance_ms(61000);
    settle();
    hp_eq_int(request("POST", "/api/publish", "hello", ""), 202, "after a minute it may ask again");
    hp_advance_ms(121000);
    settle();
    says("\"answer\":\"nobody answered\"", "so is nobody");
    hp_eq_int(request("POST", "/api/publish", "hello", ""), 429, "and has the same rest: no question after the other keeps the panel awake");
    hp_advance_ms(61000);
    request("POST", "/api/try", "hello", DOCUMENT);
    hp_advance_ms(290000);
    settle();
    request("POST", "/api/publish", "hello", "");
    hp_advance_ms(20000);
    settle();
    hp_eq_str(plug_loan_id(), "", "a trial ends at its time, asked about or not");
    says("\"answer\":\"waiting\"", "the question stays");
    press_keep();
    says("\"answer\":\"done\"", "and a yes still stores it");
    hp_eq_str(fake_plugins_put_text(), DOCUMENT, "whole");
    request("POST", "/api/try", "hello", DOCUMENT);
    request("POST", "/api/publish", "hello", "");
    hp_emit(PLUG_VERB_OVER "keep");
    settle();
    says("\"answer\":\"waiting\"", "a press that was on its way when the question came up is none");
    press_keep();
    says("\"answer\":\"done\"", "the press stores it");
    hp_eq_str(fake_plugins_put_text(), DOCUMENT, "every byte arrived");
    hp_eq_str(fake_keep_peek("local-edit", "shown", NULL), "hello", "and it opens again after a restart");
    hp_eq_int(request("GET", "/api/file", "hello", NULL), 200, "it reads back");
    hp_eq_str(s_reply, DOCUMENT, "the bytes read back are the bytes sent");
    hp_eq_int(request("GET", "/api/file", "absent", NULL), 404, "an absent file");
}

/* hello is what the person kept. */
static void only_a_press_changes_what_a_restart_opens(void)
{
    hp_home();
    request("POST", "/api/try", "other", DOCUMENT);
    hp_advance_ms(301000);
    settle();
    hp_eq_int(request("POST", "/api/stop", "", ""), 200, "a stop that comes after the trial's time");
    hp_eq_str(fake_keep_peek("local-edit", "shown", NULL), "hello", "leaves the kept design kept");
    fake_plugins_hold("second", "1", 9);
    hp_eq_int(request("POST", "/api/show", "second", ""), 200, "another stored one opens");
    says("\"shown\":\"second\"", "and is said to be shown");
    hp_eq_str(fake_keep_peek("local-edit", "shown", NULL), "hello", "for now only");
    request("POST", "/api/stop", "", "");
    says("\"shown\":\"\"", "nothing is shown at home");
    cap_plugins_remove("second", NULL, 0);
}

static void replace_elsewhere(void) { fake_plugins_hold("store-app", "1", 9); cap_plugins_remove("store-app", NULL, 0); }

static void a_file_that_changes_is_cut(void)
{
    static char big[1500];
    memset(big, ' ', sizeof big - 1);
    memcpy(big, DOCUMENT, sizeof DOCUMENT - 1);
    request("POST", "/api/try", "hello", big);
    request("POST", "/api/publish", "hello", "");
    press_keep();
    from_t reader = { 0 };
    request_from("GET", "/api/file", "hello", NULL, &reader);
    hp_check(!reader.broken && strlen(s_reply) == sizeof big - 1, "a stored file in three pieces arrives");
    from_t other = { .between = replace_elsewhere };
    request_from("GET", "/api/file", "hello", NULL, &other);
    hp_check(other.broken, "one is cut when storage changes meanwhile, also by an install from elsewhere");
}

static void no_room_is_said_before_the_question(void)
{
    static const char *const NAMES[] = { "r1", "r2", "r3", "r4", "r5", "r6", "r7" };
    size_t have = cap_plugins_installed(NULL, 0), filled = 0;
    for (; have + filled < CAP_PLUGINS_MAX - 1; filled++) fake_plugins_hold(NAMES[filled], "1", 9);
    request("POST", "/api/try", "eighth", DOCUMENT);
    hp_eq_int(request("POST", "/api/publish", "eighth", ""), 507, "with no room for it nobody is asked");
    hp_eq_int(request("POST", "/api/publish", "hello", ""), 202, "one that replaces a stored one needs none");
    hp_advance_ms(121000);
    settle();
    hp_advance_ms(61000);
    request("POST", "/api/try", "eighth", DOCUMENT);
    while (filled--) cap_plugins_remove(NAMES[filled], NULL, 0);
    hp_eq_int(request("POST", "/api/publish", "eighth", ""), 202, "with room again they are");
    hp_advance_ms(121000);
    settle();
    hp_advance_ms(61000);
}

static void a_slow_head_is_given_up(void)
{
    local_edit_head_t head = { 0 };
    hp_check(local_edit_head_goes_on(&head, true, 7000000) && head.begun == 7000000, "a head begins");
    hp_check(local_edit_head_goes_on(&head, false, 11900000), "it may take a while");
    hp_check(!local_edit_head_goes_on(&head, false, 12000000), "but five seconds in all, a byte a second or not");
    hp_check(local_edit_head_goes_on(&head, true, 12000000) && local_edit_head_goes_on(&head, false, 12900000), "the next one has its own time");
    hp_check(!local_edit_head_goes_on(&head, false, 13000000), "but one second, after one that never came whole");
    hp_check(local_edit_head_goes_on(&head, true, 13000000) && !local_edit_head_goes_on(&head, false, 14000000), "and so has the third");
    head.begun = 0;
    hp_check(local_edit_head_goes_on(&head, true, 20000000) && local_edit_head_goes_on(&head, false, 24900000), "after a whole one it is five again");
}

static void removing_takes_a_press(void)
{
    hp_eq_int(request("POST", "/api/remove", "absent", ""), 404, "an absent one");
    hp_eq_int(request("POST", "/api/remove", "hello", ""), 202, "the person is asked");
    hp_check(strcmp(fake_plugins_last_remove(), "hello") != 0, "nothing is removed yet");
    hp_advance_ms(1300);
    hp_emit(PLUG_VERB_OVER "keep");
    hp_eq_str(fake_plugins_last_remove(), "hello", "the press removes it, on the UI task: a removal puts the app's own bytes back");
    settle();
    hp_check(fake_keep_peek("local-edit", "shown", NULL) == NULL, "and it is not opened again");
}

/* The script's log: the set under test links no python, so the test answers the weak symbol. */
static const char *s_printed = "";
size_t cap_python_log(char *out, size_t room)
{
    snprintf(out, room, "%s", s_printed);
    return strlen(out);
}

static void a_program_is_held_not_shown(void)
{
    hp_home();
    hp_eq_int(request("POST", "/api/try", "app", "{\"lumilang\":1,\"script\":\"x=1\"}"), 200, "a Python app is taken");
    hp_eq_str(plug_loan_id(), "", "and not shown");
    request("POST", "/api/publish", "app", "");
    press_keep();
    hp_eq_str(fake_plugins_put_kind(), "python", "kept, it is stored as a Python app");
}

static void store_on_the_browser_page(void)
{
    from_t page = { .origin = "http://10.0.2.15", .code = local_edit_code() };
    request_from("POST", "/api/connect", "", "", &page);
    memcpy(s_token, strstr(s_reply, "\"token\":\"") + 9, sizeof s_token - 1);
    request("POST", "/api/try", "paged", DOCUMENT);
    hp_eq_int(request("POST", "/api/publish", "paged", ""), 202, "the page's Store is taken");
    settle();
    says("\"answer\":\"waiting\"", "and asks at the panel: a program could say it is the page");
    press_keep();
    says("\"answer\":\"done\"", "the press stores it");
    hp_eq_str(fake_keep_peek("local-edit", "shown", NULL), "paged", "it opens again after a restart");
}

/* Closed strings and braces: enough to tell a whole JSON text from one that lost its end. */
static bool whole_json(const char *text)
{
    int depth = 0;
    bool quoted = false;
    for (; *text; text++) {
        if (quoted && *text == '\\' && text[1]) text++;
        else if (*text == '"') quoted = !quoted;
        else if (!quoted) depth += (*text == '{' || *text == '[') - (*text == '}' || *text == ']');
    }
    return !quoted && depth == 0;
}

static void the_longest_status_arrives_whole(void)
{
    static char printed[1024];
    memset(printed, '\n', sizeof printed - 1);
    memcpy(printed, "first", 5);
    memcpy(printed + sizeof printed - 5, "last", 4);
    s_printed = printed;
    request("POST", "/api/try", "hello", DOCUMENT);
    plug_dispatch_text("a.field.with.a.very.long.verb.of.its.own", "a_field_with_a_long_name_too", "\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01 and a text that is longer than an event keeps", false);
    request("GET", "/api/status", "", NULL);
    hp_check(whole_json(s_reply) && strstr(s_reply, "first\\u000a") && strstr(s_reply, "last\"}"), "the script's whole log is in it: %s", s_reply);
    hp_check(strstr(s_reply, "\"cut\":true") != NULL, "a text too long for an event says that it was cut");
    s_printed = "a line\npassword hunter2\n<Redact>10.1.2.3</Redact> seen";
    request("GET", "/api/status", "", NULL);
    hp_check(!strstr(s_reply, "hunter2") && !strstr(s_reply, "10.1.2.3") && strstr(s_reply, " seen"), "a script's log is masked too: %s", s_reply);
    s_printed = "";
}

static void log_answers(from_t *from) { request_from("GET", "/api/log", "", NULL, from); }

static void the_log_hides_what_follows_a_secret_word(void)
{
    from_t reader = { 0 };
    ESP_LOGE("net", "joined with password hunter2");
    ESP_LOGE("net", "at <Redact>192.168.7.9</Redact> now");
    ESP_LOGE("net", "%0140d <Redact>192.168.7.8</Redact>", 1);
    ESP_LOGE("net", "a plain line");
    log_answers(&reader);
    hp_check(strstr(s_reply, "a plain line") != NULL, "a line is read: %s", s_reply);
    hp_check(strstr(s_reply, "joined with pass***") != NULL && !strstr(s_reply, "hunter2"), "a password is not: %s", s_reply);
    hp_check(strstr(s_reply, "at *** now") && !strstr(s_reply, "192.168"), "nor is what SEC-70 marks, its closing mark cut off or not: %s", s_reply);
    hp_check(strstr(s_reply, "...\n") != NULL, "a line that was longer says so");
}

static void flood(void)
{
    for (int line = 0; line < 12; line++) ESP_LOGE("flood", "%0100d", line);
}

static void a_reader_of_the_log_is_told_what_it_missed(void)
{
    from_t reader = { 0 };
    log_answers(&reader);
    char next[24];
    snprintf(next, sizeof next, "%.*s", (int) strcspn(reader.head + 8, "\r"), reader.head + 8);
    hp_check(!strstr(s_reply, " lost"), "a first reader missed nothing: %s", s_reply);
    from_t again = { .since = next };
    ESP_LOGE("net", "only this");
    log_answers(&again);
    hp_eq_str(s_reply, "E (net) only this\n", "it goes on where it was");
    for (int round = 0; round < 20; round++) flood();
    log_answers(&again);
    hp_check(strstr(s_reply, "bytes lost here]"), "a gap has its length: %s", s_reply);
    from_t slow = { .between = flood };
    log_answers(&slow);
    hp_check(!slow.broken && strstr(s_reply, "bytes lost here]"), "a gap that opens while it reads is marked in its place");
    from_t old = { .since = "1.5" };
    log_answers(&old);
    hp_check(!strncmp(s_reply, "[the log before this is lost]\n", 30), "a position in a log that is gone is none in this one: %s", s_reply);
}

static void no_flood_of_lines_pushes_a_press_out(void)
{
    request("POST", "/api/try", "hello", DOCUMENT);
    hp_emit("lamp.pressed");
    for (int round = 0; round < 20; round++) flood();
    says("\"event\":\"lamp.pressed\"", "the press is still there");
    for (int press = 0; press < 9; press++) hp_emit("lamp.more");
    request("GET", "/api/status", "", NULL);
    const char *first = strstr(s_reply, "\"events\":[{\"n\":");
    int oldest = first ? atoi(first + 15) : 0, presses = 0;
    for (const char *at = s_reply; (at = strstr(at, "\"event\":")); at++) presses++;
    hp_check(presses == 8 && oldest > 2, "eight are kept and their numbers show what went: %s", s_reply);
}

static int other_hook(const char *format, va_list arguments) { return vprintf(format, arguments); }

static void another_log_hook_outlives_it(void)
{
    vprintf_like_t ours = esp_log_set_vprintf(other_hook);
    hp_home();
    hp_open("local-edit");
    if (local_edit_on()) hp_emit("local.toggle");
    settle();
    hp_check(esp_log_set_vprintf(ours) == other_hook, "what hooked the log after it is still hooked when it is off");
    hp_emit("local.toggle");
    settle();
    ESP_LOGE("net", "once");
    connect_with(local_edit_code());
    request("GET", "/api/log", "", NULL);
    const char *first = strstr(s_reply, "once");
    hp_check(first && !strstr(first + 1, "once"), "on again, a line comes once: %s", s_reply);
}

static void no_call_acts_on_another_screen(void)
{
    request("POST", "/api/try", "hello", DOCUMENT);
    hp_eq_int(request("POST", "/api/state", "", "{\"n\":1}"), 200, "the design on trial takes values");
    hp_eq_int(request("POST", "/api/state", "", "{\"n\":}"), 422, "a fault in them is said");
    hp_open("local-edit");
    hp_eq_int(request("POST", "/api/state", "", "{\"n\":1}"), 409, "what the person opened instead does not");
}

static void turn_off(void) { if (local_edit_on()) hp_emit("local.toggle"); }

static void turning_off_waits_for_the_server_elsewhere(void)
{
    hp_home();
    hp_open("local-edit");
    settle();
    int before = local_edit_host_ends;
    for (int round = 0; round < 3; round++) flood();
    from_t reader = { .between = turn_off };
    log_answers(&reader);
    hp_check(reader.broken, "an answer that lost its log is cut, not ended");
    hp_eq_int(local_edit_host_ends, before, "the UI task does not wait for the server's task, which may wait for it");
    hp_emit("local.toggle");
    hp_eq_int(local_edit_host_ends, before, "on again before it ended");
    hp_check(strstr(hp_state(), "\"on\":4,") && !hp_state_str("code")[0], "nothing answers yet, so no address and no code: %s", hp_state());
    settle();
    hp_check(strstr(hp_state(), "\"on\":1,") && hp_state_str("code")[0], "they come with the server: %s", hp_state());
    hp_eq_int(local_edit_host_ends, before + 1, "the worker ended it");
    hp_check(local_edit_on(), "and it is on");
    connect_with(local_edit_code());
}

/* A body during which the person ends the connection at the panel. */
static int pull_and_end(void *context, void *out, size_t room)
{
    hp_emit(PLUG_VERB_OVER "end");
    return pull_body(context, out, room);
}

static void nothing_shows_for_a_connection_that_ended(void)
{
    hp_home();
    s_pull = pull_and_end;
    hp_eq_int(request("POST", "/api/try", "late", DOCUMENT), 401, "an upload whose connection was ended meanwhile is refused");
    s_pull = pull_body;
    settle();
    hp_eq_str(plug_loan_id(), "", "and not shown");
    connect_with(local_edit_code());
}

static int pull_cut(void *context, void *out, size_t room) { return (void) context, (void) out, (void) room, -1; }

static void a_cut_upload_leaves_the_app_an_app(void)
{
    hp_eq_int(request("POST", "/api/try", "tool", "{\"lumilang\":1,\"script\":\"x=1\"}"), 200, "an app is held");
    s_pull = pull_cut;
    hp_eq_int(request("POST", "/api/try", "tool", DOCUMENT), 507, "the next upload is cut");
    s_pull = pull_body;
    request("POST", "/api/publish", "tool", "");
    settle();
    hp_check(strstr(s_sheet, "\"ask\":3") != NULL, "it is asked about as one: %s", s_sheet);
    press_keep();
    hp_eq_str(fake_plugins_put_kind(), "python", "what is kept is still an app");
    request("POST", "/api/try", "tool", "{\"lumilang\":1,\"script\":\"x=2\"}");
    request("POST", "/api/publish", "tool", "");
    settle();
    hp_check(strstr(s_sheet, "\"ask\":4") != NULL, "over a stored one the question says that it replaces: %s", s_sheet);
    hp_emit(PLUG_VERB_OVER "no");
}

/* The glass writes the code in two groups of three. */
static void code_shows(const char *what)
{
    char grouped[8];
    snprintf(grouped, sizeof grouped, "%.3s %.3s", local_edit_code(), local_edit_code() + 3);
    hp_eq_str(hp_state_str("code"), grouped, what);
}

static void the_screen_turns_it_on_and_shows_the_code(void)
{
    hp_open("local-edit");
    hp_tick();
    bool was = local_edit_on();
    hp_emit("local.toggle");
    hp_check(local_edit_on() != was, "a tap turns it over");
    hp_eq_str(fake_keep_peek("local-edit", "on", NULL), local_edit_on() ? "1" : "0", "the choice is kept");
    if (!local_edit_on()) hp_emit("local.toggle");
    settle();
    code_shows("the glass shows the code");
    hp_eq_str(hp_state_str("address"), "10.0.2.15", "the glass names the address to open");
}

extern bool local_edit_host_starts;
extern const char *local_edit_host_address;

/* What the glass says of the server: 0 off, 1 its address and code, 2 no network, 3 it did not start, 4 it starts in a moment. */
static void glass_says(int shown, const char *what)
{
    char key[12];
    snprintf(key, sizeof key, "\"on\":%d,", shown);
    hp_check(strstr(hp_state(), key) != NULL, "%s: %s", what, hp_state());
}

static void address_and_code_show_only_when_the_page_answers(void)
{
    hp_open("local-edit");
    if (local_edit_on()) hp_emit("local.toggle");
    settle();
    glass_says(0, "off");
    hp_eq_str(hp_state_str("code"), "", "no code while off");

    local_edit_host_starts = false;
    hp_emit("local.toggle");
    glass_says(3, "a server that did not start is said");
    hp_eq_str(hp_state_str("code"), "", "with no code to type");
    hp_check(local_edit_on(), "it stays turned on, so a restart tries again");
    hp_emit("local.again");
    glass_says(3, "a second try that fails says so again");
    local_edit_host_starts = true;
    hp_emit("local.again");
    glass_says(1, "one that starts shows the address, with no restart");
    hp_emit("local.toggle");
    glass_says(0, "and it can be turned off");
    settle();
    hp_emit("local.again");
    glass_says(0, "a try while it is off turns nothing on");

    local_edit_host_address = "";
    hp_emit("local.toggle");
    glass_says(2, "no network is said");
    hp_eq_str(hp_state_str("code"), "", "with no code to type");
    local_edit_host_address = "10.0.2.15";
    hp_tick();
    glass_says(1, "the network came");
    hp_eq_str(hp_state_str("address"), "10.0.2.15", "its address is shown");
    code_shows("and the code");
    local_edit_host_address = "";
    hp_tick();
    glass_says(2, "the network went: the address is gone from the glass");
    local_edit_host_address = "10.0.2.15";
    hp_tick();
}

static int s_screen_reads;
static bool no_memory(const char *name, plug_sink_fn sink, void *context) { (void) name, (void) sink, (void) context; s_screen_reads++; return false; }

static void the_switch_stays_without_room_for_the_screen(void)
{
    const plug_entry_t *self = hp_open("local-edit");
    hp_check(self->api->view() == plug_view_doc, "the screen is read and parsed");
    plug_set_builtin(no_memory);
    const char *bare = self->api->view();
    hp_check(bare != plug_view_doc && strstr(bare, "\"emit\":\"local.toggle\"") != NULL, "without memory the switch is still there");
}

/* Also what a refused screen meets: each read parses the page again. */
static void the_screen_is_read_twice_not_at_every_tick(void)
{
    s_screen_reads = 0;
    hp_open("local-edit");
    for (int i = 0; i < 5; i++) hp_tick();
    hp_eq_int(s_screen_reads, 2, "read when it opens and with its first state, then left alone");
}

static void a_plain_document_is_hosted_and_a_script_is_not(void)
{
    const plug_entry_t *self = hp_open("local-edit");
    hp_eq_int(self->api->reload((const uint8_t *) "{\"lumilang\":1,\"script\":\"x=1\"}", 28), ESP_ERR_NOT_SUPPORTED,
              "a document with a script is python-host's");
    hp_check(*self->api->own_view, "its own page is its own view (SEC-63)");
    hp_eq_int(self->api->reload((const uint8_t *) DOCUMENT, strlen(DOCUMENT)), ESP_OK, "a plain document is taken");
    hp_check(!*self->api->own_view, "a document on loan is not: its switch is not the page's (SEC-63)");
    hp_check(self->api->view() != NULL, "its view parses where it lies");
    hp_eq_int(self->api->reload(NULL, 0), ESP_OK, "the loan ends");
    hp_check(*self->api->own_view, "and the page is its own again (SEC-63)");
}

/* The panel's language, as an image that has the setting tells it. */
static const char *s_language;
const char *plug_language(void) { return s_language; }

static void the_question_speaks_the_panels_language(void)
{
    request("POST", "/api/try", "sprache", DOCUMENT);
    request("POST", "/api/publish", "sprache", "");
    settle();
    hp_check(strstr(s_sheet, "\"de\":0") != NULL, "a question is English: %s", s_sheet);
    s_language = "de-DE";
    settle();
    hp_check(strstr(s_sheet, "\"de\":1") != NULL, "and German on a panel set to it: %s", s_sheet);
    s_language = NULL;
    hp_emit(PLUG_VERB_OVER "no");
    hp_advance_ms(61000);
}

/* A question is in memory alone, the design on trial in storage: what a power cut during the question leaves. */
static void a_power_cut_during_the_question_is_a_no(void)
{
    fake_plugins_hold("kept", "1", 9);
    fake_plugins_hold(LOCAL_EDIT_TRIAL, "1", 9);
    hp_boot();
    hp_tick();
    hp_eq_str(fake_plugins_last_remove(), LOCAL_EDIT_TRIAL, "what was on trial is taken out of storage");
    hp_check(cap_plugins_installed(NULL, 0) == 1, "the design asked about is gone, what was kept is not");
    hp_eq_str(plug_loan_id(), "", "and nothing of it opens");
    hp_check(!s_sheet[0], "nor is anything asked: %s", s_sheet);
    cap_plugins_remove("kept", NULL, 0);
}

int main(void)
{
    fake_reset_all();
    fake_plugins_provide_defaults();
    plug_set_store(&STORE);
    plug_set_over(keep_sheet);
    a_power_cut_during_the_question_is_a_no();
    hp_eq_int(connect_with(local_edit_code()), 503, "off, even the code opens nothing");
    hp_open("local-edit");
    hp_emit("local.toggle");
    hp_home();
    the_code_opens_one_connection();
    five_wrong_codes_draw_a_new_one();
    another_site_is_refused_and_the_allowed_one_is_answered();
    a_trial_stores_nothing_and_ends();
    keeping_takes_a_press();
    only_a_press_changes_what_a_restart_opens();
    a_file_that_changes_is_cut();
    no_room_is_said_before_the_question();
    a_slow_head_is_given_up();
    the_question_speaks_the_panels_language();
    removing_takes_a_press();
    a_program_is_held_not_shown();
    store_on_the_browser_page();
    the_longest_status_arrives_whole();
    the_log_hides_what_follows_a_secret_word();
    a_reader_of_the_log_is_told_what_it_missed();
    no_flood_of_lines_pushes_a_press_out();
    a_cut_upload_leaves_the_app_an_app();
    nothing_shows_for_a_connection_that_ended();
    turning_off_waits_for_the_server_elsewhere();
    another_log_hook_outlives_it();
    no_call_acts_on_another_screen();
    the_screen_turns_it_on_and_shows_the_code();
    address_and_code_show_only_when_the_page_answers();
    a_plain_document_is_hosted_and_a_script_is_not();
    the_switch_stays_without_room_for_the_screen();
    the_screen_is_read_twice_not_at_every_tick();

    return hp_done("local-edit");
}
