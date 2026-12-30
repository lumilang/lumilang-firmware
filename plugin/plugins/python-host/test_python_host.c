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

/* A store of one copy that keeps the yes with it, as PluginFS does. */
static bool s_allowed, s_keeps = true;

static const uint8_t *take(const char *id, size_t *length, char *why, size_t why_size)
{
    (void) id;
    (void) why;
    (void) why_size;
    *length = strlen(GRANTED);
    return (const uint8_t *) GRANTED;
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
    hp_open("python-host");
    s_allowed = false;

    hp_open("tiny");
    hp_check(asks(), "a network app nobody allowed shows the question, not the app");
    hp_check(has("any device on your home network and any server on the internet"), "which says what it may reach");
    hp_check(nothing_lent(), "and is lent no network");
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
    hp_check(app_shown() && lent(), "Allow lends the script's sha256 as plugc wrote it and shows the app");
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

static void other_shapes_are_refused(void)
{
    static const char *const MALFORMED[] = {
        "{\"hardware\":{\"i2c\":{\"bus\":0}},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":true},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00FF10AB00000000000000000000000000000000000000000000000000000042\"},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00ff\"},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\"}},\"script\":\"x\"}",
    };
    s_allowed = true;
    hp_open("tiny");
    for (size_t index = 0; index < sizeof MALFORMED / sizeof MALFORMED[0]; index++)
        hp_check(python_host_api.reload((const uint8_t *) MALFORMED[index], strlen(MALFORMED[index])) == ESP_ERR_INVALID_ARG,
                 "a grant of another shape refuses the app (%u)", (unsigned) index);
    hp_check(lent(), "and the app before keeps its grant");
    hp_open("python-host");

    hp_check(python_host_api.reload((const uint8_t *) GRANTED, strlen(GRANTED)) == ESP_OK && nothing_lent(),
             "granted bytes that are no loan of the store have no yes");
    python_host_api.reload(NULL, 0);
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
    hp_check(app_shown() && lent(), "Start again shows the app, with its network");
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
    fake_python_over = "the script's top level raised, script stopped: Traceback (most recent call last):   File \"script\", line 1, in <module>\nValueError: no such room";
    hp_tick();
    hp_check(has("ValueError: no such room") && !has("Traceback"), "of a traceback the error itself is shown");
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

int main(void)
{
    hp_boot();
    taken_and_left();
    asked_before_the_network();
    other_shapes_are_refused();
    a_stopped_app_says_so();
    return hp_done("python-host");
}
