/* @req PLG-186
 * Local editing on the host: the routes a browser calls, the code on the glass, the origin rule, the mailbox and the
 * host of a stored document, with the `plugins` capability's double behind them and no socket.
 *
 *     python3 plugin/host/harness.py test local-edit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static char s_reply[1600];

/* One request; the reply's text in s_reply, its status returned. */
static int request(const char *method, const char *path, const char *id, const char *code, const char *origin,
                   const char *text, const char **allow_origin)
{
    body_t body = { text ? text : "", 0 };
    local_edit_request_t asked = { .method = method, .path = path, .id = id, .kind = text && strstr(text, "\"script\"")
                                   ? "python" : "document", .code = code, .origin = origin, .host = "10.0.2.15",
                                   .bytes = (uint32_t) strlen(body.text), .pull = pull_body, .context = &body };
    local_edit_reply_t reply = { .body = s_reply, .room = sizeof s_reply };
    local_edit_route(&asked, &reply);
    if (reply.owned) {
        snprintf(s_reply, sizeof s_reply, "%.*s", (int) reply.length, reply.body);
        free(reply.body);
    } else if (reply.body == s_reply) {
        s_reply[reply.length < sizeof s_reply ? reply.length : sizeof s_reply - 1] = '\0';
    }
    if (allow_origin) *allow_origin = reply.allow_origin;
    return reply.status;
}

static const char DOCUMENT[] = "{\"lumilang\":1,\"id\":\"hello\",\"root\":{\"type\":\"label\",\"id\":\"hi\",\"text\":\"Hello\"}}";

static void the_page_needs_no_code_and_the_api_does(void)
{
    hp_eq_int(request("GET", "/", "", "", "", NULL, NULL), 200, "the page answers without a code");
    hp_eq_int(request("GET", "/api/status", "", "", "", NULL, NULL), 401, "the status needs the code");
    hp_eq_int(request("GET", "/api/status", "", local_edit_code(), "", NULL, NULL), 200, "the status with the code");
    hp_check(strstr(s_reply, "\"files\":[]") != NULL, "an empty board lists no files: %s", s_reply);
}

static void five_wrong_codes_draw_a_new_one(void)
{
    char before[8];
    snprintf(before, sizeof before, "%s", local_edit_code());
    for (int attempt = 0; attempt < 5; attempt++) request("GET", "/api/status", "", "000000x", "", NULL, NULL);
    hp_check(strcmp(before, local_edit_code()) != 0, "the code after five misses is new (%s, was %s)",
             local_edit_code(), before);
    hp_eq_int(request("GET", "/api/status", "", local_edit_code(), "", NULL, NULL), 429,
              "for a minute even the right code is refused");
    hp_advance_ms(61000);
    hp_eq_int(request("GET", "/api/status", "", before, "", NULL, NULL), 401, "the old code no longer opens it");
    hp_eq_int(request("GET", "/api/status", "", local_edit_code(), "", NULL, NULL), 200, "the new one does");
}

static void another_site_is_refused_and_the_allowed_one_is_answered(void)
{
    const char *allow = NULL;
    hp_eq_int(request("POST", "/api/stop", "", local_edit_code(), "https://evil.example", "", &allow), 403,
              "another site's request is refused, code or not");
    hp_eq_int(request("OPTIONS", "/api/put", "", "", "https://lumilang.ai", NULL, &allow), 204, "a preflight");
    hp_eq_str(allow ? allow : "(none)", "https://lumilang.ai", "the allowed site is answered by name");
    hp_eq_int(request("GET", "/api/status", "", local_edit_code(), "http://10.0.2.15", NULL, &allow), 200,
              "the panel's own page");
    hp_check(allow == NULL, "the panel's own page needs no CORS header");
}

static void a_document_is_stored_listed_and_read_back(void)
{
    hp_eq_int(request("POST", "/api/put", "hello", local_edit_code(), "", DOCUMENT, NULL), 200, "a document is stored");
    hp_eq_str(fake_plugins_put_kind(), "document", "it is stored as a document");
    hp_eq_str(fake_plugins_put_text(), DOCUMENT, "every byte arrived, pulled in pieces");
    request("GET", "/api/status", "", local_edit_code(), "", NULL, NULL);
    hp_check(strstr(s_reply, "{\"id\":\"hello\",\"bytes\":") != NULL, "the status lists it: %s", s_reply);
    hp_eq_int(request("GET", "/api/file", "hello", local_edit_code(), "", NULL, NULL), 200, "it reads back");
    hp_eq_str(s_reply, DOCUMENT, "the bytes read back are the bytes sent");
    hp_eq_int(request("GET", "/api/file", "absent", local_edit_code(), "", NULL, NULL), 404, "an absent file");
}

/* The script's log: the set under test links no python, so the test answers the weak symbol. */
static const char *s_printed = "";
size_t cap_python_log(char *out, size_t room)
{
    snprintf(out, room, "%s", s_printed);
    return strlen(out);
}

static void a_log_too_long_for_the_status_is_cut_whole(void)
{
    static char printed[1000];
    int cut_short = 0;
    for (size_t letters = 0; letters < 12; letters++) {
        memset(printed, '\n', sizeof printed - 1);
        memset(printed, 'a', letters);
        s_printed = printed;
        request("GET", "/api/status", "", local_edit_code(), "", NULL, NULL);
        cut_short += strcmp(s_reply + strlen(s_reply) - 2, "\"}") != 0;
    }
    s_printed = "";
    hp_eq_int(cut_short, 0, "the status stays whole JSON at every length of a log that does not fit");
}

static void a_script_is_stored_as_a_python_app(void)
{
    hp_eq_int(request("POST", "/api/put", "app", local_edit_code(), "", "{\"lumilang\":1,\"script\":\"x=1\"}", NULL), 200,
              "a Python app is stored");
    hp_eq_str(fake_plugins_put_kind(), "python", "it is stored as a Python app");
}

static void show_and_stop_go_through_the_ui_task(void)
{
    hp_open("local-edit");
    hp_eq_int(request("POST", "/api/show", "local-edit", local_edit_code(), "", "", NULL), 200, "show is taken");
    hp_eq_int(request("POST", "/api/show", "local-edit", local_edit_code(), "", "", NULL), 503,
              "a second ask waits for the first to be taken");
    hp_tick();
    hp_eq_str(fake_keep_peek("local-edit", "shown", NULL), "local-edit", "what is shown is kept for the next boot");
    hp_eq_int(request("POST", "/api/stop", "", local_edit_code(), "", "", NULL), 200, "stop is taken");
    hp_tick();
    hp_check(fake_keep_peek("local-edit", "shown", NULL) == NULL, "stop forgets what was shown");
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
    code_shows("the glass shows the code");
    hp_eq_str(hp_state_str("address"), "10.0.2.15", "the glass names the address to open");
}

extern bool local_edit_host_starts;
extern const char *local_edit_host_address;

/* What the glass says of the server: 0 off, 1 its address and code, 2 no network, 3 it did not start. */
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
    hp_tick();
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
    plug_set_builtin(no_memory, NULL);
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

int main(void)
{
    fake_reset_all();
    fake_plugins_provide_defaults();
    hp_boot();

    the_page_needs_no_code_and_the_api_does();
    five_wrong_codes_draw_a_new_one();
    another_site_is_refused_and_the_allowed_one_is_answered();
    a_document_is_stored_listed_and_read_back();
    a_log_too_long_for_the_status_is_cut_whole();
    a_script_is_stored_as_a_python_app();
    show_and_stop_go_through_the_ui_task();
    the_screen_turns_it_on_and_shows_the_code();
    address_and_code_show_only_when_the_page_answers();
    a_plain_document_is_hosted_and_a_script_is_not();
    the_switch_stays_without_room_for_the_screen();
    the_screen_is_read_twice_not_at_every_tick();

    return hp_done("local-edit");
}
