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
 * and has a dozen different ways to fail - and until now not one of those
 * paths had ever been executed anywhere, because reaching them meant standing
 * up a store that returns the wrong thing on purpose.
 *
 * Six of those ways used to be one. esp_http_client_open() answers
 * ESP_ERR_HTTP_CONNECT for a name that does not resolve, a connection that is
 * never made, a TLS handshake that runs out of time, one that cannot allocate
 * and one whose certificate the bundle will not vouch for - and cap_https
 * passed that single code up, so the panel printed the same four words for all
 * five, plus a sixth case where there was no network to begin with. Those are
 * six different things to go and do something about. The cases below are what
 * holds them apart, and each one asserts the sentence rather than the code,
 * because the sentence is the product.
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

#include "cap_https.h"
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

/* One helper for the shape all of these share: arrange a store, arrange a
 * failure, reload, and read the sentence off the panel. */
static void store_fails_with(esp_err_t err, const char *why)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_fail_why("device.json", err, why);

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
}

/* ---------------------------------------------------------- five failures
 *
 * These five arrived as one code and one sentence until now, because
 * esp_http_client_open() answers ESP_ERR_HTTP_CONNECT for all of them and
 * cap_https passed that straight on. They are here as five cases rather than
 * one parameterised loop on purpose: what is being asserted is that a person
 * standing at the panel is told something different in each, and the
 * difference is the words, so the words have to appear in the file.
 *
 * The measurements each case programs are what the capability would have taken
 * on the device - milliseconds, the largest free block, the verify flags. The
 * double cannot measure, so the test supplies them; what is under test here is
 * that the plugin puts them on the screen next to a sentence that matches.
 */

static void when_there_is_no_network_yet(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", CATALOGUE);
    /* Not a failure of the store at all: the panel has not associated. This
     * is the state every boot passes through - plug_start_all() runs before
     * the Wi-Fi is started and the association callback lands later still -
     * and the capability used to answer ESP_OK right through it. */
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("no network yet",
             "a panel with no address says so, rather than blaming a store it "
             "never managed to ask");
    hp_check(strstr(note(), "store") == NULL,
             "and does not name the store at all, because the store is not "
             "the thing that is wrong");
    hp_eq_int(fake_https_call_count(), 0,
              "and nothing was fetched, because there was nowhere to fetch "
              "from - the capability refused before the request");
}

static void when_the_link_comes_back(void)
{
    /* The other half, and the one a latching cap_tcp_up() fails. The link was
     * refused a moment ago; nothing about this plugin or the capability may
     * remember that. */
    fake_tcp_set_up(ESP_OK);
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("2 sets",
             "a link that arrives after the first attempt is used - the answer "
             "to 'is there a network' is asked again, not remembered");
}

static void when_the_name_does_not_resolve(void)
{
    store_fails_with(ESP_ERR_NOT_FOUND, "name did not resolve, 4021ms");
    note_has("does not resolve",
             "a name that DNS will not answer for is a DNS problem, and saying "
             "'unreachable' sends whoever reads it to look at the wrong thing");
}

static void when_the_connection_never_completes(void)
{
    store_fails_with(CAP_HTTPS_ERR_NO_CONNECTION,
                     "no tcp to host, errno 113, 4021ms");
    note_has("cannot reach the store",
             "a TCP connection that never completed is the one failure that "
             "really is 'unreachable'");
    note_has("no tcp",
             "and the capability's own finding is carried through: it probed "
             "the host over plain TCP after the request failed, and that did "
             "not complete either, so nothing above TCP was ever reached");
}

static void when_the_handshake_runs_out_of_time(void)
{
    store_fails_with(ESP_ERR_TIMEOUT, "tcp ok, TLS timed out at 12000ms, 88k block");
    note_has("ran out of time",
             "a handshake that did not finish in the budget is a different "
             "problem from a connection that was never made");
    note_has("tcp ok",
             "and the panel says the TCP connection did complete, which is the "
             "line that separates 'the network is broken' from 'TLS is slow'");
}

static void when_the_handshake_cannot_allocate(void)
{
    store_fails_with(ESP_ERR_NO_MEM, "no heap: 34k free, 9k block");
    note_has("memory",
             "mbedTLS needs a large contiguous allocation and a panel with a "
             "framebuffer and a plugin set may not have one - which arrives as "
             "the same ESP_ERR_HTTP_CONNECT as a timeout and is not one");
    note_has("9k block",
             "and the number is on the screen, because 'not enough memory' "
             "without a figure cannot be acted on");
}

static void when_the_certificate_is_refused(void)
{
    store_fails_with(ESP_ERR_NOT_ALLOWED, "cert not trusted (0x8)");
    note_has("certificate",
             "a chain the bundle will not vouch for is named as such - it is "
             "the one of these five that no amount of waiting or retrying "
             "fixes");
}

static void when_the_store_is_unreachable(void)
{
    /* Kept, because it is the case the panel actually reported from real
     * hardware and the one this whole change started from. What it asserts
     * now is that ESP_ERR_HTTP_CONNECT no longer stands for everything. */
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_fail("device.json", CAP_HTTPS_ERR_NO_CONNECTION);

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has("cannot reach the store",
             "an unreachable store is named as one, and distinguished from a "
             "store that answered badly - only one of the two is fixed by "
             "waiting");
    hp_check(strstr(note(), "unreachable") == NULL,
             "and not with the word 'unreachable', which described the panel's "
             "ignorance rather than the store's state and covered four "
             "different faults with four different fixes");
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

/* Found on a booted panel, not reasoned about:
 * ~/research/verify-store-remote.md #1.4. A good fetch puts rows on screen;
 * a later failed one used to leave those rows exactly as they were - still
 * built, still tappable - under a note that said the fetch had just failed.
 * Tapping one of them still committed cap_store_follow() to a channel from
 * the catalogue the panel had just rejected. @req PLG-20 */
static void when_a_fetch_fails_after_a_good_one(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", CATALOGUE);

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    hp_check(strstr(hp_doc(), "Home screen") && strstr(hp_doc(), "Calculator"),
              "sanity: the good fetch put both published sets on screen");

    fake_https_fail("device.json", CAP_HTTPS_ERR_NO_CONNECTION);
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();

    note_has("cannot reach the store",
             "the failure is reported");
    hp_check(strstr(hp_doc(), "Home screen") == NULL &&
              strstr(hp_doc(), "Calculator") == NULL,
              "and the previous fetch's rows do not survive the failure - a "
              "note saying the store could not be reached must not sit above "
              "a list of sets from before, still offered as though nothing "
              "happened");

    int before = fake_store_follow_count();
    hp_emit("follow.0");
    hp_eq_int(fake_store_follow_count(), before,
              "and a tap where a row used to be follows nothing - the panel "
              "must not commit an OTA channel change on the strength of a "
              "catalogue it just rejected");
}

/* The other window the same hazard opens through: not a fetch that has
 * already landed FAILED, but one still in flight. A reload tap must not
 * leave the previous catalogue's rows up (and tappable) for the whole round
 * trip while a new one is fetched. @req PLG-20 */
static void when_reload_is_tapped_before_the_new_fetch_lands(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", CATALOGUE);

    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    hp_check(strstr(hp_doc(), "Home screen") && strstr(hp_doc(), "Calculator"),
              "sanity: the good fetch put both published sets on screen");

    hp_emit("reload");
    hp_tick();
    hp_eq_int(hp_tasks_pending(), 1,
              "the new fetch is genuinely in flight, not already settled");
    hp_check(strstr(hp_doc(), "Home screen") == NULL &&
              strstr(hp_doc(), "Calculator") == NULL,
              "and the previous fetch's rows are gone the moment reload is "
              "tapped - they must not wait for the new fetch to land, good "
              "or bad, before coming off screen");

    int before = fake_store_follow_count();
    hp_emit("follow.0");
    hp_eq_int(fake_store_follow_count(), before,
              "so a tap where a row used to be follows nothing while the "
              "reload it started is still in flight");

    hp_settle(5000);
    hp_tick();
    hp_check(strstr(hp_doc(), "Home screen") && strstr(hp_doc(), "Calculator"),
              "and the new fetch still lands normally once it completes");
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
    note_has("cannot reach the store",
             "and reports the failure rather than crashing");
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

    when_there_is_no_network_yet();
    when_the_link_comes_back();
    when_the_store_is_unreachable();
    when_the_name_does_not_resolve();
    when_the_connection_never_completes();
    when_the_handshake_runs_out_of_time();
    when_the_handshake_cannot_allocate();
    when_the_certificate_is_refused();
    when_the_catalogue_is_too_large();
    when_the_catalogue_is_nonsense();
    when_the_store_is_empty();
    when_a_fetch_fails_after_a_good_one();
    when_reload_is_tapped_before_the_new_fetch_lands();
    when_a_set_is_a_zero_length_body();
    when_the_image_has_no_store();
    a_fixture_from_disk();

    return hp_done("plugin-manager");
}
