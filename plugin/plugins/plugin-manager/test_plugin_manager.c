/* @req PLG-20
 * @req PLG-21
 * @req SEC-2
 *
 * The store, on the panel, without a store or a panel.
 *
 *     python3 plugin/host/harness.py test plugin-manager
 *
 * This is the plugin the harness was worth building for. It fetches over
 * HTTPS on a task it starts itself, parses a document somebody else wrote,
 * and has five different ways to fail - and until now not one of those paths
 * had ever been executed anywhere, because reaching them meant standing up a
 * store that returns the wrong thing on purpose.
 *
 * Three things make it testable here. The double answers what the test says
 * and refuses everything else, so a wrong URL is a failed test rather than a
 * silent 404. The double *records*, so "which URL, in what order, and what did
 * it send" are assertions. And the task the plugin starts does not run until
 * this file pumps it, so "the fetch is in flight and here is what the panel
 * shows meanwhile" is a state a test can stand in - which is the state the
 * whole phase machinery exists for.
 */
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

/* A catalogue the way the store publishes one. Kept small and literal: the
 * point of the test is the plugin's reading of it, and a fixture on disk would
 * put the interesting part in another file. The fixture path is exercised in
 * the size case below, where the content genuinely does not matter. */
static const char CATALOGUE[] =
    "{\"sets\":["
    "{\"id\":\"home\",\"title\":\"Home screen\",\"state\":\"published\"},"
    "{\"id\":\"draft\",\"title\":\"Not yet\",\"state\":\"draft\"},"
    "{\"id\":\"calc\",\"title\":\"Calculator\",\"state\":\"published\"}"
    "]}";

static const char *note(void)
{
    return hp_state_str("note");
}

static void note_has(const char *needle, const char *what)
{
    const char *n = note();
    hp_check(n && strstr(n, needle), "%s (the panel said: %s)",
             what, n ? n : "(nothing)");
}

/* Open the app and get it as far as having asked, without answering: one tick
 * to start the fetch, a second so whatever it decided reaches the screen. */
static void ask(void)
{
    hp_open("plugin-manager");
    hp_tick();
    hp_tick();
}

static void a_fetch_that_is_still_in_flight(void)
{
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", CATALOGUE);

    hp_open("plugin-manager");
    hp_check(hp_state() == NULL,
             "opening renders with no state, so the note init() wrote is not "
             "on screen yet");
    /* And it never will be. init() sets \"tap reload to ask the store\" and
     * the first tick() replaces it with \"asking the store...\" before
     * anything is drawn, so that sentence is a string no person has ever
     * seen. Asserted as it is, not as it reads. */

    hp_tick();
    hp_tick();
    /* The task exists and has run nothing. On a panel this is the second and
     * a half while TLS negotiates; here it is a state the test simply stands
     * in. A harness that ran the task body inside xTaskCreate would have
     * stepped straight over it. */
    hp_eq_int(hp_tasks_pending(), 1, "asking the store starts one task");
    note_has("asking the store",
             "and the panel says so while it is in flight, rather than showing "
             "an empty list");
    hp_eq_int(fake_https_call_count(), 0,
              "and nothing has been fetched yet, because ticking the UI does "
              "not run the worker - which is the whole second and a half this "
              "state exists to cover");

    int ms = hp_settle(5000);
    hp_check(ms >= 0, "the fetch finishes");
    hp_eq_int(hp_tasks_pending(), 0, "and the task is gone, not leaked");
}

static void what_it_asked_for(void)
{
    hp_eq_int(fake_https_call_count(), 1, "exactly one request was made");
    hp_eq_str(fake_https_last_url(), "https://store.example/device.json",
              "for device.json under the origin this image carries - the "
              "catalogue written for a panel, not the one written for a person");
    hp_eq_str(fake_https_last_method(), "GET",
              "with GET: reading the store changes nothing");
}

static void what_it_read(void)
{
    hp_tick();
    note_has("2 sets", "a draft set is not offered - a button that cannot work "
                       "is worse than no button");
    hp_check(strstr(hp_doc(), "Home screen") && strstr(hp_doc(), "Calculator"),
             "and the two published ones are on screen");
    hp_check(strstr(hp_doc(), "Not yet") == NULL,
             "and the draft is not");
}

static void following_one(void)
{
    hp_emit("follow.0");
    hp_eq_str(fake_store_followed(),
              "https://store.example/sets/home/firmware.json",
              "following a set writes one URL, built from the origin and the "
              "set id");
    note_has("following", "and the panel says so");
    note_has("home", "naming the set");

    /* Nothing is installed. The panel now follows a different channel and the
     * update happens when the watch task next looks; a note saying
     * "installing" would describe a progress bar that does not exist. */
    hp_check(strstr(note(), "install") == NULL,
             "and does not claim to be installing anything");

    hp_emit("follow.9");
    hp_eq_int(fake_store_follow_count(), 1,
              "a set that is not in the list is ignored rather than followed "
              "by index arithmetic");
}

static void when_the_store_refuses(void)
{
    fake_store_refuse_follow("that origin is not the one this image trusts");
    hp_emit("follow.1");
    note_has("refused", "a follow the panel's own rules reject is reported");
    note_has("not the one this image trusts",
             "with the reason store_url.c gave, not a generic failure");
}

/* ------------------------------------------------------------------ faults
 *
 * Every one of these is a branch that had never been executed. SEC-2 is the
 * argument: the paths nobody exercises are where the bugs are.
 */

static void when_the_store_is_unreachable(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_fail("device.json", 0x7002);        /* ESP_ERR_HTTP_CONNECT */

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("store unreachable",
             "an unreachable store is named as one, and distinguished from a "
             "store that answered badly - only one of the two is fixed by "
             "waiting");
}

static void when_the_catalogue_is_too_large(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    /* CAT_MAX is 2048 and the buffer includes its terminator, so 2048 bytes
     * of body is one too many. The capability refuses it outright rather than
     * truncating - a truncated JSON document parses to nonsense and nobody
     * notices for a week - and this asserts the plugin says which of its two
     * failures happened. */
    fake_https_reply_of_size("device.json", 2048);

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("catalogue too large",
             "a response that does not fit is refused by the capability and "
             "reported as the size problem it is");
}

static void when_the_catalogue_is_nonsense(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", "{\"sets\": [ this is not json");

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("did not parse",
             "a document that does not parse is said out loud rather than "
             "leaving an empty list that looks like an empty store");
}

static void when_the_store_is_empty(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", "{\"sets\":[]}");

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("no published set",
             "a store with nothing published is a different sentence from a "
             "store that could not be reached");
}

static void when_a_set_is_a_zero_length_body(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_https_reply("device.json", "");

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("did not parse",
             "an empty body is not an empty catalogue");
}

/* Runs first, and has to. @req PLG-31
 *
 * The task this refuses is no longer this plugin's: under PLG-31 the runtime
 * owns one shared worker, created on the first submit anywhere in the image
 * and never before. So the only moment a refused xTaskCreate can reach this
 * plugin is the first submit of the process, and this case is what makes it
 * that. The failure it covers is the same one and is now larger than it was -
 * a device with no room for the pool has no plugin that can do work at all -
 * which is a reason for the branch to keep existing rather than to delete it.
 */
static void when_the_worker_cannot_start(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_https_reply("device.json", CATALOGUE);
    hp_refuse_next_task(1);

    hp_emit("reload");
    ask();
    note_has("could not start the fetch",
             "a device with no room for the runtime's worker says so instead "
             "of waiting forever for a fetch that never began");
    hp_eq_int(hp_tasks_pending(), 0, "and there is no task");
    hp_eq_int(fake_https_call_count(), 0, "and nothing was fetched");

    /* Put the panel back where the next case expects it. A failed fetch leaves
     * the phase FAILED, which is correct - it does not retry on its own - and
     * reload is what a person standing at the panel does about that. */
    hp_emit("reload");
}

static void when_the_image_has_no_store(void)
{
    fake_reset_all();                    /* nothing registered: no application */
    /* No reply programmed on purpose: with no origin the URL is a bare
     * "device.json", which nothing serves, and the double refuses it the way
     * the capability would. */

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    /* cap_store_origin() answers "" when the application never registered, so
     * the URL is a bare "device.json" and nothing serves it. The panel must
     * still say something a person can act on rather than crash on a NULL
     * origin - which is what the capability's empty-string default is for. */
    hp_eq_str(fake_https_last_url(), "device.json",
              "an image whose application forgot to provide the store asks for "
              "a URL with no origin");
    note_has("unreachable", "and reports the failure rather than crashing");
}

static void a_fixture_from_disk(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_fixture("device.json", "store/device.json");

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("sets", "a captured document from disk drives the plugin the same "
                     "way a literal does - which is what makes a reference "
                     "implementation's own captures usable as evidence");
}

int main(void)
{
    fake_reset_all();
    hp_boot();

    when_the_worker_cannot_start();
    a_fetch_that_is_still_in_flight();
    what_it_asked_for();
    what_it_read();
    following_one();
    when_the_store_refuses();

    when_the_store_is_unreachable();
    when_the_catalogue_is_too_large();
    when_the_catalogue_is_nonsense();
    when_the_store_is_empty();
    when_a_set_is_a_zero_length_body();
    when_the_image_has_no_store();
    a_fixture_from_disk();

    return hp_done("plugin-manager");
}
