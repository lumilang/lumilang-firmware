/* @req PLG-77
 *
 * plug_request.c on a host `cc`: the request decision, with a clock this test
 * moves by hand and a "world" it makes up. No broker, no PluginFS, no ESP-IDF -
 * the same split panel/test/test_plug_requires.c makes for PLG-47's own
 * decision, and for the same reason: the interesting behaviour here is a
 * deadline and four states, and none of it needs a board to be wrong on.
 */
#include <stdio.h>
#include <string.h>

#include "plug_request.h"

static int fails;

#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fails++;                                                       \
            printf("  FAIL %s:%d  ", __FILE__, __LINE__);                  \
            printf(__VA_ARGS__);                                           \
            printf("\n");                                                  \
        }                                                                  \
    } while (0)

#define SECOND 1000000LL

static plug_request_world_t nothing(void)
{
    plug_request_world_t w = {0};
    return w;
}

static plug_request_world_t arriving(const char *id)
{
    plug_request_world_t w = {0};
    w.arriving = true;
    w.arriving_id = id;
    return w;
}

static plug_request_world_t installed(void)
{
    plug_request_world_t w = {0};
    w.installed = true;
    return w;
}

static plug_request_world_t holding(const char *version, uint32_t length)
{
    plug_request_world_t w = installed();
    snprintf(w.version, sizeof(w.version), "%s", version);
    w.length = length;
    return w;
}

/* ------------------------------------------------------------- the states */

static void test_nothing_asked(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();
    CHECK(plug_request_state(&r, &w, 0) == PLUG_REQUEST_NONE,
          "a request nobody opened is not in any state");
    /* And not even when the board happens to hold something: a plugin sitting
     * on storage that nobody asked for is not this request's business. */
    plug_request_world_t got = installed();
    CHECK(plug_request_state(&r, &got, 0) == PLUG_REQUEST_NONE,
          "an unopened request stays NONE however full the board is");
}

static void test_waiting_then_unanswered(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();
    CHECK(plug_request_open(&r, &w, "clock-face", 0) == NULL, "open refused");

    CHECK(plug_request_state(&r, &w, 0) == PLUG_REQUEST_WAITING,
          "just asked is waiting");
    CHECK(plug_request_state(&r, &w, 119 * SECOND) == PLUG_REQUEST_WAITING,
          "one second short of the deadline is still waiting");
    /* The boundary is inclusive, and it is the boundary this file's own
     * constant names rather than a number retyped here. */
    CHECK(plug_request_state(&r, &w, PLUG_REQUEST_WAIT_US) == PLUG_REQUEST_UNANSWERED,
          "at the deadline it is unanswered");
    CHECK(plug_request_state(&r, &w, 600 * SECOND) == PLUG_REQUEST_UNANSWERED,
          "and stays unanswered - nothing here retries");
}

static void test_arriving_is_only_this_id(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();
    plug_request_open(&r, &w, "clock-face", 0);

    plug_request_world_t mine = arriving("clock-face");
    CHECK(plug_request_state(&r, &mine, SECOND) == PLUG_REQUEST_ARRIVING,
          "a push for the id we asked for is our answer");

    /* Somebody pushing an unrelated module while we wait is not an answer,
     * and reporting it as one would show a progress bar for another
     * plugin's bytes. */
    plug_request_world_t theirs = arriving("sonos-remote");
    CHECK(plug_request_state(&r, &theirs, SECOND) == PLUG_REQUEST_WAITING,
          "a push for a different id leaves us waiting");
}

static void test_arriving_outlives_the_deadline(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();
    plug_request_open(&r, &w, "clock-face", 0);

    plug_request_world_t mine = arriving("clock-face");
    CHECK(plug_request_state(&r, &mine, 10 * PLUG_REQUEST_WAIT_US) == PLUG_REQUEST_ARRIVING,
          "bytes still streaming past the deadline are being answered now - "
          "calling that unanswered would contradict the receiver");
}

static void test_installed_beats_the_clock(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();
    plug_request_open(&r, &w, "clock-face", 0);

    plug_request_world_t done = installed();
    CHECK(plug_request_state(&r, &done, 10 * PLUG_REQUEST_WAIT_US) == PLUG_REQUEST_INSTALLED,
          "a push that landed answers the request whatever the clock says");
}

static void test_state_is_pure(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();
    plug_request_open(&r, &w, "clock-face", 0);
    plug_request_world_t done = installed();

    /* Read twice. A state that cleared itself on being read would show
     * "installed" to whichever redraw happened to land first and nothing to
     * every other one. */
    CHECK(plug_request_state(&r, &done, SECOND) == PLUG_REQUEST_INSTALLED, "first read");
    CHECK(plug_request_state(&r, &done, SECOND) == PLUG_REQUEST_INSTALLED, "second read");
    CHECK(r.open, "reading a state does not close the request");
}

static void test_update_of_a_held_id(void)
{
    plug_request_t r = {0};
    plug_request_world_t before = holding("0.2.0", 4096);
    CHECK(plug_request_open(&r, &before, "clock-face", 0) == NULL, "open refused");
    plug_request_baseline(&r, &before);

    CHECK(plug_request_state(&r, &before, SECOND) == PLUG_REQUEST_WAITING,
          "the copy already on storage is not the answer");
    CHECK(plug_request_state(&r, &before, PLUG_REQUEST_WAIT_US) == PLUG_REQUEST_UNANSWERED,
          "and does not stop the wait running out");

    plug_request_world_t newer = holding("0.3.0", 4096);
    CHECK(plug_request_state(&r, &newer, SECOND) == PLUG_REQUEST_INSTALLED,
          "a different version landing is");
    plug_request_world_t rebuilt = holding("0.2.0", 5000);
    CHECK(plug_request_state(&r, &rebuilt, SECOND) == PLUG_REQUEST_INSTALLED,
          "and so is the same version with different bytes");

    CHECK(plug_request_open(&r, &newer, "sonos-remote", 2 * SECOND) == NULL,
          "an installed update is replaced");
    CHECK(!r.held, "and the new request does not inherit its baseline");

    plug_request_t fresh = {0};
    plug_request_world_t none = nothing();
    plug_request_open(&fresh, &none, "clock-face", 0);
    plug_request_baseline(&fresh, &none);
    CHECK(plug_request_state(&fresh, &newer, SECOND) == PLUG_REQUEST_INSTALLED,
          "an id the board did not hold is installed once it is on storage");
}

/* ---------------------------------------------------------- what is opened */

static void test_only_one_live_request(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();
    CHECK(plug_request_open(&r, &w, "clock-face", 0) == NULL, "the first is fine");
    CHECK(plug_request_open(&r, &w, "sonos-remote", SECOND) != NULL,
          "a second while the first is waiting is refused");
    CHECK(!strcmp(r.id, "clock-face"), "and the refusal left the first alone");

    plug_request_world_t mine = arriving("clock-face");
    CHECK(plug_request_open(&r, &mine, "sonos-remote", 2 * SECOND) != NULL,
          "refused while the first is arriving too");

    /* A finished or expired request is replaced without complaint - otherwise
     * a board that asked once and was never answered could never ask again. */
    CHECK(plug_request_open(&r, &w, "sonos-remote", PLUG_REQUEST_WAIT_US) == NULL,
          "an expired request is replaced");
    CHECK(!strcmp(r.id, "sonos-remote"), "by the new id");

    plug_request_t r2 = {0};
    plug_request_open(&r2, &w, "clock-face", 0);
    plug_request_world_t done = installed();
    CHECK(plug_request_open(&r2, &done, "sonos-remote", SECOND) == NULL,
          "an installed request is replaced");
}

static void test_ids_that_are_refused(void)
{
    plug_request_t r = {0};
    plug_request_world_t w = nothing();

    CHECK(plug_request_open(&r, &w, NULL, 0) != NULL, "NULL");
    CHECK(plug_request_open(&r, &w, "", 0) != NULL, "empty");
    CHECK(plug_request_open(&r, &w, "0123456789abcdef", 0) != NULL,
          "one byte too long for PluginFS to store");
    CHECK(plug_request_open(&r, &w, "012345678901234", 0) == NULL,
          "and the longest that does fit is accepted");

    /* The charset gate. Every one of these would otherwise be interpolated
     * into the published JSON with a bare %s. */
    plug_request_t r2 = {0};
    CHECK(plug_request_open(&r2, &w, "a\"b", 0) != NULL, "a quote");
    CHECK(plug_request_open(&r2, &w, "a\\b", 0) != NULL, "a backslash");
    CHECK(plug_request_open(&r2, &w, "a b", 0) != NULL, "a space");
    CHECK(plug_request_open(&r2, &w, "a{b", 0) != NULL, "a brace");
    CHECK(plug_request_open(&r2, &w, "clock-face.v2_1", 0) == NULL,
          "dot, dash and underscore are ordinary plugin-id bytes");

    /* A refusal leaves the request untouched - it does not half-open one that
     * a later state read would then report as waiting for an id nobody could
     * push. Checked on a request that has only ever been refused. */
    plug_request_t never = {0};
    plug_request_open(&never, &w, "a\"b", 0);
    plug_request_open(&never, &w, "", 0);
    CHECK(!never.open, "nothing refused ever opened a request");
    CHECK(plug_request_state(&never, &w, SECOND) == PLUG_REQUEST_NONE,
          "and it reads as nothing asked");
}

/* ------------------------------------------------------------- the payload */

static void test_the_line(void)
{
    char out[192];
    size_t n = plug_request_line(out, sizeof(out), "clock-face", "0.2.0",
                                 "a1b2c3", "esp32c3");
    CHECK(!strcmp(out, "{\"id\":\"clock-face\",\"have\":\"0.2.0\","
                       "\"set\":\"a1b2c3\",\"target\":\"esp32c3\"}"),
          "the request reads: %s", out);
    CHECK(n == strlen(out), "the length is what snprintf would report");

    /* A board that has never seen this id says so with an empty `have` - that
     * is the difference between "update me" and "install this" for whoever
     * reads the topic, so it must not be omitted or filled in with a guess. */
    plug_request_line(out, sizeof(out), "clock-face", "", "a1b2c3", "esp32c3");
    CHECK(strstr(out, "\"have\":\"\"") != NULL, "an empty have is still a field: %s", out);

    /* PANEL_TARGET is NULL off the toolchain (store_url.h), and a request from
     * a host build must still be a JSON object rather than "(null)". */
    plug_request_line(out, sizeof(out), "clock-face", NULL, NULL, NULL);
    CHECK(!strcmp(out, "{\"id\":\"clock-face\",\"have\":\"\",\"set\":\"\","
                       "\"target\":\"\"}"),
          "NULLs become empty fields, not the word null: %s", out);

    /* Truncation is the caller's to notice, the usual snprintf contract. */
    char small[8];
    size_t want = plug_request_line(small, sizeof(small), "clock-face", "", "", "");
    CHECK(want >= sizeof(small), "a short buffer reports what it wanted: %zu", want);
    CHECK(strlen(small) == sizeof(small) - 1, "and is still terminated");
}

static void test_state_names(void)
{
    /* These four words are the capability seam (cap_plugins.c maps them back).
     * A rename here silently breaks a screen, so they are asserted. */
    CHECK(!strcmp(plug_request_state_name(PLUG_REQUEST_NONE), "none"), "none");
    CHECK(!strcmp(plug_request_state_name(PLUG_REQUEST_WAITING), "waiting"), "waiting");
    CHECK(!strcmp(plug_request_state_name(PLUG_REQUEST_ARRIVING), "arriving"), "arriving");
    CHECK(!strcmp(plug_request_state_name(PLUG_REQUEST_INSTALLED), "installed"), "installed");
    CHECK(!strcmp(plug_request_state_name(PLUG_REQUEST_UNANSWERED), "unanswered"), "unanswered");
}

/* The same rule the receiver now applies to a *pushed* id, not only to one
 * this board asks for - panel_plug_mqtt.c's parse_begin_header() calls exactly
 * this function. Asserted here as a published surface rather than only through
 * plug_request_open(), because that is what it now is. @req PLG-78 */
static void test_the_id_rule_is_shared(void)
{
    CHECK(plug_request_id_ok("clock-face"), "an ordinary id");
    CHECK(plug_request_id_ok("a"), "one byte is an id");
    CHECK(!plug_request_id_ok(NULL), "NULL is not");
    CHECK(!plug_request_id_ok(""), "nor empty");
    CHECK(!plug_request_id_ok("0123456789abcdef"), "nor one PluginFS cannot store");
    CHECK(!plug_request_id_ok("a\"b"), "nor one that would end a JSON string");
    CHECK(!plug_request_id_ok("a\\b"), "nor one carrying an escape");
    CHECK(!plug_request_id_ok("../x"), "nor one shaped like a path");
}

int main(void)
{
    struct { const char *name; void (*fn)(void); } tests[] = {
        { "nothing asked",               test_nothing_asked },
        { "waiting, then unanswered",    test_waiting_then_unanswered },
        { "arriving is only this id",    test_arriving_is_only_this_id },
        { "arriving outlives the wait",  test_arriving_outlives_the_deadline },
        { "installed beats the clock",   test_installed_beats_the_clock },
        { "state is pure",               test_state_is_pure },
        { "an update of a held id",      test_update_of_a_held_id },
        { "only one live request",       test_only_one_live_request },
        { "ids that are refused",        test_ids_that_are_refused },
        { "the published line",          test_the_line },
        { "the state words",             test_state_names },
        { "the id rule is shared",       test_the_id_rule_is_shared },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        printf("%s\n", tests[i].name);
        tests[i].fn();
    }
    printf(fails ? "\n%d check(s) failed\n" : "\nall checks passed\n", fails);
    return fails ? 1 : 0;
}
