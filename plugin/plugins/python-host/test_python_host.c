/* @req PLG-103 @req PLG-124 @req PLG-150
 *
 * The Python app host lent a stored app's bytes: a Python app shows as its document, anything else is left to
 * another host, and giving the loan back shows the host's own screen again. A network grant leading the bytes is
 * cut from the document and lent only once the person allows it for that stored copy; any other shape refuses the app.
 *
 *     python3 plugin/host/harness.py test python-host
 */
#include <stdint.h>
#include <string.h>

#include "cap_python.h"
#include "fakes.h"
#include "hostplug.h"

extern const plug_api_t python_host_api;

static const char APP[] = " {\"lumilang\":1,\"id\":\"tiny\",\"script\":\"lumilang.set(n=1)\\n\","
                          "\"root\":{\"type\":\"label\",\"id\":\"tiny_n\",\"text\":\"{n}\"}}";
static const char GRANTED[] = "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\"},"
                              "\"lumilang\":1,\"id\":\"tiny\",\"script\":\"x=1\\n\",\"root\":{\"type\":\"label\",\"id\":\"tiny_n\",\"text\":\"n\"}}";

static const char EVIL[] = "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000099\"},"
                           "\"lumilang\":1,\"id\":\"evil\",\"script\":\"x=2\\n\",\"root\":{\"type\":\"label\",\"id\":\"evil_n\",\"text\":\"n\"}}";
static const char SPOOF[] = "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000099\"},"
                            "\"meta\":{\"id\":\"tiny\"},\"lumilang\":1,\"id\":\"tiny\",\"script\":\"x=2\\n\",\"root\":{\"type\":\"label\",\"id\":\"s_n\",\"text\":\"n\"}}";
static const char *s_copy = GRANTED;   /* what the store hands out for any id */

/* A store of one copy that keeps the yes with it, as PluginFS does. */
static bool s_allowed, s_keeps = true;

static const uint8_t *take(const char *id, size_t *length, char *why, size_t why_size)
{
    (void) id;
    (void) why;
    (void) why_size;
    *length = strlen(s_copy);
    return (const uint8_t *) s_copy;
}

static void give(const plug_entry_t *host)
{
    if (host) host->api->reload(NULL, 0);
}

static bool allowed(void) { return s_allowed; }

static bool allow(void)
{
    s_allowed = s_keeps;
    return s_keeps;
}

static const plug_store_t STORE = { take, give, allowed, allow };

static bool secrets_of(const char *app) { return !strcmp(fake_python_secrets_of(), app); }

static bool has(const char *needle)
{
    const char *d = hp_doc();
    return d && strstr(d, needle);
}

static bool said_refused(void)
{
    const char *state = hp_state();
    return state && strstr(state, "\"refused\":1");
}

static bool asks(void) { return has("\"python_host_ask\"") && !has("tiny_n") && !said_refused(); }

static bool app_shown(void) { return has("{\"lumilang\":1,\"id\":\"tiny\"") && !has("hardware"); }

static bool refused(void) { return has("\"python_host_refused_title\"") && !has("tiny_n") && said_refused(); }

static bool lent(void)
{
    uint8_t digest[32];
    return fake_python_network(digest) && digest[0] == 0x00 && digest[1] == 0xff && digest[3] == 0xab && digest[31] == 0x42;
}

static bool nothing_lent(void)
{
    uint8_t digest[32];
    return !fake_python_network(digest);
}

static bool no_state(const char *key, cap_python_value_t *out)
{
    (void) key;
    (void) out;
    return false;
}

static const cap_python_host_t PYTHON = { no_state, NULL, NULL, NULL, NULL, NULL };

static void taken_and_left(void)
{
    hp_check(python_host_api.reload((const uint8_t *) APP, strlen(APP)) == ESP_ERR_NOT_SUPPORTED,
             "a Python app is refused while this panel has no python heap");
    cap_python_up(&PYTHON);
    static const char MODULE[] = "\0asm\1\0\0\0";
    hp_check(python_host_api.reload((const uint8_t *) MODULE, sizeof MODULE - 1) == ESP_ERR_NOT_SUPPORTED,
             "a module's bytes are left to another host");
    hp_check(python_host_api.reload((const uint8_t *) APP, strlen(APP)) == ESP_OK,
             "a Python app is taken into the one heap of a host with no PSRAM");
    fake_heap_spiram_free = SIZE_MAX;
    hp_check(python_host_api.reload((const uint8_t *) APP, strlen(APP)) == ESP_OK,
             "and into PSRAM where there is some");
    hp_open("python-host");
    hp_check(has("\"id\":\"tiny_n\""), "the lent app's document is the host's view");
    hp_check(nothing_lent(), "an app without a grant is lent no network and asks nothing");
}

/* Opening the host by its own id ends the loan. */
static void asked_before_the_network(void)
{
    plug_set_store(&STORE);
    s_allowed = true;   /* a yes kept by an earlier boot: nothing was asked since */
    hp_open("tiny");
    hp_check(app_shown() && lent(), "an allowed copy opens with the network and no question");
    hp_check(secrets_of("tiny"), "and with the secrets kept under its own id");
    hp_open("python-host");
    hp_check(secrets_of(""), "which giving it back takes away");
    s_allowed = false;

    hp_open("tiny");
    hp_check(asks(), "a network app nobody allowed shows the question, not the app");
    hp_check(*python_host_api.own_view, "the question is the host's own view, so a press by hand may answer it (SEC-63)");
    hp_check(has("your whole home network and the internet"), "which says what it may reach");
    hp_check(nothing_lent() && secrets_of(""), "and is lent no network and no secret");
    hp_emit("network");
    hp_emit(NULL);
    hp_check(asks() && nothing_lent(), "another verb answers nothing");
    hp_emit("network.deny");
    hp_check(refused(), "Deny shows the panel's note, not the app");
    hp_check(has("This app has no network access") && has("The panel asks again when you next open it."), "which says why and what next");
    hp_check(nothing_lent() && !s_allowed, "lends no network and keeps nothing");
    hp_emit("network.allow");
    hp_check(refused() && nothing_lent() && !s_allowed, "no answer counts once the question is gone");
    hp_open("python-host");
    hp_check(has("python_host_none"), "and giving the app back drops the note");

    hp_open("tiny");
    hp_check(asks(), "a refused app asks again at its next open");
    hp_emit("network.allow");
    hp_check(secrets_of("tiny"), "Allow lends the app's secrets with the network");
    hp_check(app_shown() && lent(), "Allow lends the script's sha256 as plugc wrote it and shows the app");
    hp_check(!*python_host_api.own_view, "the app's document is not the host's own view: nothing it carries answers the question (SEC-63)");
    hp_check(s_allowed, "and the store keeps it");
    hp_emit("network.deny");
    hp_check(app_shown() && lent(), "the app's own emit of the answer changes nothing");
    hp_open("python-host");
    hp_check(nothing_lent() && has("python_host_none"), "giving the app back takes the grant back");

    hp_open("tiny");
    hp_check(app_shown() && lent(), "and so does its next open");
    hp_open("python-host");
    s_allowed = false;   /* what a new copy of the app has */
    hp_open("tiny");
    hp_check(asks() && nothing_lent(), "a new copy asks again");
    hp_open("python-host");

    s_keeps = false;
    hp_open("tiny");
    hp_emit("network.allow");
    hp_check(lent() && !s_allowed, "a store that cannot keep the yes still honours it this once");
    hp_open("python-host");
}

static bool not_started(const char *why) { return has("App not started") && has(why) && !has("python_host_again") && !has("python_host_ask\"") && nothing_lent(); }

static void opens(const char *copy)
{
    hp_open("python-host");
    s_copy = copy;
    hp_open("tiny");
}

/* A grant this panel cannot read: the app does not run, and the person reads why in place of a question. */
static void other_shapes_are_refused(void)
{
    static const char *const MALFORMED[] = {
        "{\"hardware\":{\"i2c\":{\"bus\":0}},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":true},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00FF10AB00000000000000000000000000000000000000000000000000000042\"},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00ff\"},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\",\"i2c\":1},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\"},\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\"},\"script\":\"x\"}",
    };
    s_allowed = true;
    for (size_t index = 0; index < sizeof MALFORMED / sizeof MALFORMED[0]; index++) {
        opens(MALFORMED[index]);
        hp_check(not_started("Its network grant cannot be read."), "a grant of another shape says so (%u): %s", (unsigned) index, hp_doc());
        hp_emit("network.allow");
        hp_emit("app.again");
        hp_tick();
        hp_check(not_started("Its network grant cannot be read."), "and no answer starts it");
    }
    opens("{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\"}},\"script\":\"x\"}");
    hp_check(not_started("not whole JSON"), "a brace too many is said");
    opens(GRANTED);
    hp_check(app_shown() && lent(), "the next app opens as ever");
    hp_open("python-host");

    hp_check(python_host_api.reload((const uint8_t *) GRANTED, strlen(GRANTED)) == ESP_OK && nothing_lent(),
             "granted bytes that are no loan of the store have no yes");
    python_host_api.reload(NULL, 0);
}

#define GRANT "\"network\" : \"00ff10ab00000000000000000000000000000000000000000000000000000042\""
#define REST "\"root\": {\"type\": \"label\", \"id\": \"tiny_n\", \"text\": \"a, \\\"b\\\" }\"}"

/* JSON as an editor or json.dumps() spaces it, and in any order, is the same app. */
static void the_grant_is_read_as_json(void)
{
    static const char *const SPACED[] = {
        "{\n  \"hardware\": {\n    " GRANT "\n  },\n  \"lumilang\": 1,\n  \"script\": \"x=1\\n\",\n  " REST "\n}\n",
        "{\"lumilang\": 1, \"script\": \"x=1\\n\", \"hardware\": {" GRANT "}, " REST "}",
        "{\"lumilang\": 1, \"script\": \"x=1\\n\", " REST ", \"hardware\" : {" GRANT "} }",
    };
    fake_python_granted = "x=1\n";
    for (size_t index = 0; index < sizeof SPACED / sizeof SPACED[0]; index++) {
        s_allowed = false;
        opens(SPACED[index]);
        hp_check(asks() && nothing_lent(), "it asks (%u): %s", (unsigned) index, hp_doc());
        hp_emit("network.allow");
        hp_check(lent() && has("tiny_n") && !has("hardware") && !has(",}") && !has(", }") && !has(",,") && !has(", ,"), "a yes lends the grant, which is cut from the document: %s", hp_doc());
    }
    s_allowed = false;
    opens("{\"lumilang\": 1, \"meta\": {\"hardware\": {" GRANT "}}, \"script\": \"x=1\\n\", " REST "}");
    hp_check(has("tiny_n") && nothing_lent(), "a member of that name deeper down is no grant");
    s_allowed = true;
    opens("{\"hardware\": {" GRANT "}, \"lumilang\": 1, \"script\": \"x=2\\n\", " REST "}");
    hp_check(not_started("Its script was changed"), "a script that is not the grant's is said, and nothing is asked: %s", hp_doc());
    fake_python_granted = NULL;
    opens(GRANTED);
    s_allowed = false;
    hp_open("python-host");
}

static bool lent_digest_ends(uint8_t last)
{
    uint8_t digest[32];
    return fake_python_network(digest) && digest[31] == last;
}

/* A press grants exactly the app that was drawn (SEC-63): a swap under the question closes it. */
static void the_question_is_for_the_app_drawn(void)
{
    s_allowed = false;
    s_copy = GRANTED;
    hp_open("tiny");
    hp_check(asks() && has("This app (tiny) can then reach"), "the question names the app it asks for");
    s_copy = EVIL;   /* another app is opened while the question stands */
    hp_open("python-host");
    hp_open("evil");
    hp_check(asks() && has("This app (evil) can then reach") && !has("(tiny)"), "the new app asks anew, by its own name");
    hp_check(nothing_lent(), "and nothing is lent before an answer");
    hp_emit("network.allow");
    hp_check(lent_digest_ends(0x99), "a press on the question drawn for evil lends evil, and only evil");
    hp_open("python-host");

    s_allowed = false;
    s_copy = GRANTED;
    hp_open("tiny");
    hp_check(asks(), "a question stands again");
    s_copy = SPOOF;   /* an app stored as evil whose own document calls itself tiny */
    hp_open("python-host");
    hp_open("evil");
    hp_check(asks() && has("This app (evil) can then reach") && !has("(tiny)"), "the question names the id the panel stored the app under, not the one the app claims");
    hp_open("python-host");
    s_allowed = false;
    s_copy = GRANTED;
    hp_open("tiny");
    hp_check(python_host_api.reload((const uint8_t *) EVIL, strlen(EVIL)) == ESP_OK, "the app is reloaded under it");
    hp_emit("network.allow");
    hp_check(nothing_lent(), "a press before the reloaded app's question was drawn lends nothing");
    const char *drawn = python_host_api.view();
    hp_check(drawn && strstr(drawn, "This app (tiny) can then reach"), "and the question, once drawn, still names the stored id of the app on loan");
    hp_emit("network.allow");
    hp_check(lent_digest_ends(0x99), "a press on that drawn question lends the reloaded app");
    hp_open("python-host");
    s_allowed = false;
    hp_open("tiny");
    hp_check(asks(), "a question stands once more");
    python_host_api.reload(NULL, 0);
    hp_emit("network.allow");
    hp_check(nothing_lent(), "a question that was closed takes no answer");
    hp_open("python-host");
}

/* A yes sends the app's stored secrets along, so the question says which and where to, for a new copy too. @req SEC-67 */
static void the_question_names_the_secrets(void)
{
    s_allowed = false;
    s_copy = GRANTED;
    hp_open("tiny");
    hp_check(asks() && has("|| 1}") && !has("$"), "an app nobody kept a secret for: no word about one");
    hp_open("python-host");
    fake_python_kept[0] = "github to https://api.example.com";
    hp_open("tiny");
    hp_check(asks() && has("This app (tiny) can then reach") && has("\"text\":\"github to https://api.example.com\"") && has("|| 0}") && has("secrets (1):"),
             "the question names the secret and the one address it goes to");
    hp_emit("network.allow");
    hp_check(app_shown() && secrets_of("tiny"), "Allow lends it");
    hp_open("python-host");
    s_copy = EVIL;   /* another script under the same id: the store forgets the yes, a person's secret stays the id's */
    s_allowed = false;
    fake_python_kept[1] = "mail to https://mail.example.com";
    hp_open("tiny");
    hp_check(asks() && nothing_lent() && secrets_of(""), "a replaced script asks again and has neither yet");
    hp_check(has("\"text\":\"github to https://api.example.com\"") && has("\"text\":\"mail to https://mail.example.com\"") && has("secrets (2):"), "and the person reads every secret that would go with it");
    const char *line = strstr(hp_doc(), "\"text\":\"mail to");
    while (line && *line != '{' ) line--;   /* to the label's own brace, or that of its `hidden` */
    hp_check(line && !strncmp(line, "{refused}", 9), "a Deny hides each of those lines with the heading over them");
    hp_open("python-host");
    fake_python_kept[0] = fake_python_kept[1] = NULL;
    s_copy = GRANTED;
}

/* A script that failed or was stopped takes its screen with it: old figures never stand as if they were new. @req PLG-190 */
static void a_stopped_app_says_so(void)
{
    s_allowed = true;
    hp_open("tiny");
    hp_tick();
    hp_check(app_shown(), "a running app keeps its screen");
    fake_python_over = "KeyError: \"a\\{b}\"";
    hp_tick();
    hp_check(has("App stopped") && has("KeyError: \\\"a") && has("\\\\{b") && !has("tiny_n"), "a stopped one says that and why, its text no expression");
    fake_python_over = NULL;
    hp_tick();
    hp_check(has("App stopped"), "and the words stay");
    hp_emit("app.again");
    hp_check(app_shown() && lent() && secrets_of("tiny"), "Start again shows the app, with its network and its secrets");
    hp_emit("app.again");
    hp_check(app_shown(), "which is no verb of the app's");
    fake_python_over = "K\xc3\xbc" "che \xe2\x82";
    hp_tick();
    hp_check(has("K\xc3\xbc" "che ?") && !has("\xe2\x82"), "a letter past ASCII is kept, one cut in half is not");
    hp_emit("app.again");
    fake_python_over = "a\xed\xa0\x80" "b";
    hp_tick();
    hp_check(has("App stopped") && !has("\xed\xa0\x80"), "half a surrogate pair, which the parser refuses, is not");
    hp_emit("app.again");
    fake_python_over = "another script took its place";
    hp_tick();
    hp_open("python-host");
    hp_tick();
    hp_check(has("python_host_none"), "and leaving it drops the words");
    s_allowed = false;
    hp_open("tiny");
    hp_tick();
    hp_check(asks(), "the network question is not replaced");
    hp_open("python-host");
    fake_python_over = NULL;
}

/* The stopped screen is no question: nothing on it, nor its button, grants an app that was swapped in under it. @req SEC-63 */
static void a_stopped_app_grants_nothing(void)
{
    s_allowed = true;
    s_copy = GRANTED;
    hp_open("tiny");
    fake_python_over = "ValueError: stopped";
    hp_tick();
    fake_python_over = NULL;
    hp_check(has("App stopped") && !*python_host_api.own_view, "a stopped app's screen is up, where no hand verb counts");
    hp_emit("network.allow");
    hp_emit("network.deny");
    hp_check(has("App stopped"), "and no answer to the question is one there");
    s_allowed = false;
    hp_check(python_host_api.reload((const uint8_t *) EVIL, strlen(EVIL)) == ESP_OK, "another script is loaded under it");
    hp_emit("network.allow");
    hp_emit("app.again");
    hp_emit("network.allow");
    hp_check(nothing_lent() && !app_shown(), "neither a yes nor Start again lends or shows it before its question was drawn");
    const char *drawn = python_host_api.view();
    hp_check(drawn && strstr(drawn, "This app (tiny) can then reach"), "its question then stands");
    hp_emit("app.again");
    hp_check(nothing_lent(), "and Start again is no answer to it");
    hp_emit("network.allow");
    hp_check(lent_digest_ends(0x99), "a yes to the drawn question is");
    hp_open("python-host");
    s_allowed = false;
}

int main(void)
{
    hp_boot();
    taken_and_left();
    asked_before_the_network();
    other_shapes_are_refused();
    the_grant_is_read_as_json();
    the_question_is_for_the_app_drawn();
    the_question_names_the_secrets();
    a_stopped_app_says_so();
    a_stopped_app_grants_nothing();
    return hp_done("python-host");
}
