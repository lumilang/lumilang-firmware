/* @req PLG-20
 * @req PLG-21
 * @req SEC-2
 * @req UI-183
 * The store on the panel without a store: a fake HTTPS double answers what a case says and records what was asked.
 *
 *     python3 plugin/host/harness.py test plugin-manager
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

    unsigned views = hp_view_reads();
    hp_open("plugin-manager");
    hp_check(hp_view_reads() > views, "the store's view is read as a view, so its {note} is an expression and not text");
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

/* A catalogue read member by member, as cJSON read it: the first of a name twice, an entry that is no set skipped,
 * a `sets` that is no array listing nothing, and bytes after the JSON not read. @req PLG-133 */
static void catalogue_says(const char *body, const char *want, const char *why)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", body);
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    note_has(want, why);
}

static void when_the_catalogue_is_odd(void)
{
    catalogue_says("{\"sets\":[{\"id\":\"a\",\"id\":7,\"state\":\"published\"},\"b\",[],"
                   "{\"id\":\"c\",\"state\":\"draft\",\"state\":\"published\"}]}", "1 sets",
                   "the first id of a set named twice counts, a draft named published second stays a draft");
    catalogue_says("{\"sets\":{\"x\":{\"id\":\"a\",\"state\":\"published\"}}}", "no published set",
                   "a sets object is no list of sets");
    catalogue_says("{\"sets\":[{\"id\":\"a\",\"state\":\"published\"}]}\njunk", "1 sets",
                   "bytes after the catalogue are not read");
    catalogue_says("{\"sets\":[{\"id\":\"a\",\"state\":\"published\"}],}", "did not parse",
                   "a trailing comma does not parse");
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
 * a store-remote verification run, #1.4. A good fetch puts rows on screen;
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

/* ---------------------------------------------------- what this board holds
 *
 * @req PLG-78. The store half above is a network and a document; this half is
 * a board. The double is the real capability with a scriptable board behind it
 * (plugin/host/fakes/fake_cap_plugins.c), so what these cases script is a
 * panel that holds two modules, a push halfway through arriving, or a request
 * nobody ever answered - each of which is a state a person will actually be
 * standing in front of, and none of which a store can produce.
 */

static const char *doc_find(const char *needle)
{
    const char *d = hp_doc();
    return (d && strstr(d, needle)) ? d : NULL;
}

static void doc_shows(const char *needle, const char *what)
{
    hp_check(doc_find(needle) != NULL, "%s (looked for %s)", what, needle);
}

static void doc_hides(const char *needle, const char *what)
{
    hp_check(doc_find(needle) == NULL, "%s (found %s)", what, needle);
}

/* Open with a board behind the capability and the store answering, so a case
 * below can say what it is about rather than restating the setup. */
static void a_board_holding(void)
{
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", CATALOGUE);
    fake_plugins_provide_defaults();
    /* reload first, for the reason when_the_image_has_no_store() does it: a
     * case that follows another one inherits its phase, and only an IDLE
     * screen re-reads the store and the board. Without this these cases would
     * assert against whatever the previous one left up. */
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
}

static void when_this_image_cannot_hold_plugins(void)
{
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", CATALOGUE);
    /* Deliberately no fake_plugins_provide_defaults(): an image composed with
     * the capability on a panel whose build carries no plugin receiver. */
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();

    doc_hides("on this board",
              "a board that cannot hold a pushed plugin is not offered the "
              "subject at all - the alternative is a section of controls that "
              "each refuse");
    doc_shows("Home screen", "and the store half is exactly as it was");
}

static void what_the_board_holds(void)
{
    fake_reset_all();
    /* One module this image has no plugin for at all - PLG-49's own case, the
     * one PLUGLIST had to be extended to see - and one that shares an id with
     * a plugin the linker placed. */
    fake_plugins_hold("clock-face", "0.3.0", 9000);
    fake_plugins_hold("plugin-manager", "0.1.0", 4200);
    a_board_holding();

    doc_shows("on this board", "the board's own half is drawn");
    doc_shows("pushed, not composed",
              "bytes for an id this image has no plugin for say exactly that");
    doc_shows("on storage, not running",
              "and bytes for an id the image does link, which it is not "
              "running, are a third thing again - not folded into either "
              "neighbour");
    doc_shows("\"emit\":\"rm.clock-face\"",
              "each row carries its own removal, keyed by the plugin - a row "
              "index moves when a push lands and would aim a destructive tap "
              "at whatever took that row");
    doc_shows("Home screen", "and the sets are still below it");
}

static void what_this_image_links(void)
{
    fake_reset_all();
    fake_plugins_provide_defaults();      /* a board holding nothing at all */
    a_board_holding();

    doc_shows("in this image",
              "a plugin the linker placed, with no bytes on storage, is "
              "offered as something that could be asked for");
    doc_shows("\"emit\":\"ask.plugin-manager\"",
              "and its action is to ask, not to remove - there is nothing "
              "here to remove");
    doc_hides("\"emit\":\"rm.plugin-manager\"", "so no removal is offered for it");
}

static void asking_for_one(void)
{
    fake_reset_all();
    fake_plugins_provide_defaults();
    a_board_holding();

    hp_emit("ask.plugin-manager");
    hp_eq_int(fake_plugins_request_count(), 1, "the ask reached the board");
    hp_eq_str(fake_plugins_last_request(), "plugin-manager",
              "for the id on the row that was tapped");
    note_has("waiting for somebody to push it",
             "and the panel says what it is waiting for rather than "
             "'installing' - nothing is arriving yet, and nothing in this "
             "project answers a request on its own");
    doc_shows("asked - waiting", "the row says so too");
}

static void a_push_that_is_arriving(void)
{
    fake_reset_all();
    fake_plugins_provide_defaults();
    a_board_holding();
    hp_emit("ask.plugin-manager");

    /* Somebody answered. The only figure this screen may show is the
     * receiver's own written/total - there is no rate and no estimate
     * anywhere in this path. */
    fake_plugins_request_state("arriving", 4096, 10240);
    hp_tick();
    doc_shows("arriving 40%",
              "a percentage, because the receiver genuinely has both numbers");

    fake_plugins_request_state("arriving", 0, 0);
    hp_tick();
    doc_shows("arriving",
              "and the bare word when it does not - rather than 0%, which "
              "would be a measurement nobody took");
}

static void a_request_nobody_answered(void)
{
    fake_reset_all();
    fake_plugins_provide_defaults();
    a_board_holding();
    hp_emit("ask.plugin-manager");

    fake_plugins_request_state("unanswered", 0, 0);
    hp_tick();
    doc_shows("nobody answered",
              "the wait running out is said out loud, not left as a spinner "
              "that never stops");
}

static void when_the_board_refuses_an_ask(void)
{
    fake_reset_all();
    fake_plugins_provide_defaults();
    fake_plugins_refuse_request("already asking for one - wait for it, or "
                                "give up on it first");
    a_board_holding();

    hp_emit("ask.plugin-manager");
    note_has("refused: already asking",
             "the board's own sentence reaches the panel, in the voice "
             "trouble() uses for the store");
}

static void removing_one(void)
{
    fake_reset_all();
    fake_plugins_hold("clock-face", "0.3.0", 9000);
    fake_plugins_provide_defaults();
    a_board_holding();

    /* Nothing in this image runs clock-face, so there is nothing to be
     * surprised by and the tap is the whole interaction. */
    hp_emit("rm.clock-face");
    hp_eq_int(fake_plugins_remove_count(), 1, "the removal reached the board");
    hp_eq_str(fake_plugins_last_remove(), "clock-face", "for that id");
    note_has("removed clock-face", "and says so");
    doc_hides("pushed, not composed", "the row is gone with it");
}

static void removing_the_one_that_is_open(void)
{
    fake_reset_all();
    /* plugin-manager itself, which is the app on screen: removing it is a
     * thing a person should have meant. */
    fake_plugins_hold("plugin-manager", "0.1.0", 4200);
    fake_plugins_provide_defaults();
    a_board_holding();

    hp_emit("rm.plugin-manager");
    hp_eq_int(fake_plugins_remove_count(), 0, "the first tap removes nothing");
    note_has("tap again to remove it", "it asks first");
    doc_shows("really?", "and the button says what the next tap does");

    hp_emit("rm.plugin-manager");
    hp_eq_int(fake_plugins_remove_count(), 1, "the second tap does it");

    /* And a confirmation that is walked away from does not stay primed. */
    fake_reset_all();
    fake_plugins_hold("plugin-manager", "0.1.0", 4200);
    fake_plugins_provide_defaults();
    a_board_holding();
    hp_emit("rm.plugin-manager");
    hp_emit("reload");
    hp_settle(5000);
    hp_tick();
    doc_hides("really?", "tapping anything else takes the confirmation back");
}

static void when_the_board_refuses_a_removal(void)
{
    fake_reset_all();
    fake_plugins_hold("clock-face", "0.3.0", 9000);
    fake_plugins_provide_defaults();
    /* PluginFS has one writer, so a removal while a push is streaming is
     * refused - by the board, in its own words, not by this screen guessing. */
    fake_plugins_refuse_remove("a push is in progress - finish it or abort it first");
    a_board_holding();

    hp_emit("rm.clock-face");
    note_has("refused: a push is in progress",
             "the board's own sentence reaches the panel");
    doc_shows("pushed, not composed",
              "and the row is still there, because nothing was removed");
}

static void a_tap_on_a_row_that_has_moved(void)
{
    fake_reset_all();
    fake_plugins_hold("clock-face", "0.3.0", 9000);
    fake_plugins_provide_defaults();
    a_board_holding();

    /* The verb carries an id, so a tap that arrives after the list changed -
     * which tick() can do with no tap involved, when a push lands - resolves
     * to nothing rather than to whatever now sits at that row. Before the
     * verbs were keyed by id this was a destructive action against the wrong
     * plugin. */
    hp_emit("rm.a-plugin-this-board-never-had");
    hp_eq_int(fake_plugins_remove_count(), 0,
              "an id that is not on the screen removes nothing at all");
    doc_shows("pushed, not composed", "and the screen is untouched");
}

static void every_control_is_big_enough_to_hit(void)
{
    fake_reset_all();
    fake_plugins_hold("clock-face", "0.3.0", 9000);
    fake_plugins_provide_defaults();
    a_board_holding();

    /* lumilang/TOUCH.md rule 1: 7 mm, which is 46 px on both boards this project
     * owns (320x240 at 167 dpi, 480x320 at 165 dpi). Asserted on the document
     * rather than on a render, because the document is where the number is
     * decided and a render can only agree with it. */
    doc_shows("\"id\":\"pm_reload\",\"width\":64,\"height\":46",
              "the reload button clears the floor - it was 56x36, which did "
              "not");
    doc_shows("\"id\":\"pm_rm_clock-face\",\"width\":72,\"height\":46",
              "and so does a row's own action - named for the plugin rather "
              "than the row, so a tree dump and a test can address it after "
              "the board's contents change");
}

static void an_update_nobody_answered(void)
{
    fake_reset_all();
    fake_plugins_hold("clock-face", "0.3.0", 9000);
    fake_plugins_provide_defaults();
    a_board_holding();
    hp_emit("ask.clock-face");
    doc_shows("asked - waiting", "the request row replaces the storage row");
    doc_shows("\"emit\":\"rm.clock-face\"",
              "and still offers removing the bytes the board holds for it");

    fake_plugins_request_state("arriving", 4096, 10240);
    hp_tick();
    doc_hides("\"emit\":\"rm.clock-face\"",
              "but not while the answering push is being written");

    fake_plugins_request_state("unanswered", 0, 0);
    hp_tick();
    doc_shows("nobody answered", "a request that ran out");
    doc_shows("\"emit\":\"rm.clock-face\"",
              "offers removal again - it would otherwise last until the next ask");
}

/* Longest ids and titles the snapshot keeps (set_row_t), on a board holding
 * the most rows this screen draws. */
static const char FULL_CATALOGUE[] =
    "{\"sets\":["
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa0\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa0\",\"state\":\"published\"},"
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa1\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa1\",\"state\":\"published\"},"
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa2\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa2\",\"state\":\"published\"},"
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa3\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa3\",\"state\":\"published\"},"
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa4\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa4\",\"state\":\"published\"},"
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa5\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa5\",\"state\":\"published\"},"
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa6\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa6\",\"state\":\"published\"},"
    "{\"id\":\"set-aaaaaaaaaaaaaaaaaa7\",\"title\":\"Title aaaaaaaaaaaaaaaaaaaaaaaa7\",\"state\":\"published\"}"
    "]}";

static void a_full_board_still_lists_every_set(void)
{
    hp_settle(5000);    /* the previous case can leave a fetch in flight */
    hp_tick();
    fake_reset_all();
    static const char *const ids[] = {
        "plugin-aaaaaa-0", "plugin-aaaaaa-1", "plugin-aaaaaa-2", "plugin-aaaaaa-3",
        "plugin-aaaaaa-4", "plugin-aaaaaa-5", "plugin-aaaaaa-6", "plugin-aaaaaa-7",
    };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        fake_plugins_hold(ids[i], "0.1.0-longest-v", 9000);
    }
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", FULL_CATALOGUE);
    fake_plugins_provide_defaults();
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    doc_shows("\"emit\":\"rm.plugin-aaaaaa-7\"", "every board row is drawn");
    doc_shows("\"id\":\"set_set-aaaaaaaaaaaaaaaaaa7\"",
              "and so is the last set - the board's half does not crowd the "
              "sets out of the document");
}

/* A title has the room its id leaves, and one still too long ends in "…" at a whole character. */
static void a_long_title_is_whole_or_says_it_is_cut(void)
{
    hp_settle(5000);    /* the previous case can leave a fetch in flight */
    hp_tick();
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", "{\"sets\":["
                     "{\"id\":\"desk\",\"title\":\"Desk with a calculator and a clock\",\"state\":\"published\"},"
                     "{\"id\":\"set-aaaaaaaaaaaaaaaaaa8\",\"title\":\"Uhr mit Rechner und Wetter\303\274\303\274\303\274\303\274\",\"state\":\"published\"}"
                     "]}");
    fake_plugins_provide_defaults();
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    doc_shows("Desk with a calculator and a clock\"", "a title of 34 characters is shown whole");
    doc_shows("Uhr mit Rechner und Wetter\303\274\342\200\246\"", "a cut one keeps whole characters and ends in an ellipsis");
}

/* A set's title is the store's words, and its id goes into a URL. @req SEC-30 */
static void the_stores_words_stay_text(void)
{
    hp_settle(5000);    /* the previous case can leave a fetch in flight */
    hp_tick();
    fake_reset_all();
    fake_store_provide_defaults();
    fake_store_set_origin("https://store.example/");
    fake_https_reply("device.json", "{\"sets\":["
                     "{\"id\":\"a/../b\",\"title\":\"Not listed\",\"state\":\"published\"},"
                     "{\"id\":\"home\",\"title\":\"Den \\\"A\\\\B\\\" {x} \xff\",\"state\":\"published\"}]}");
    hp_emit("reload");
    ask();
    hp_settle(5000);
    hp_tick();
    doc_shows("\"text\":\"Den \\\"A\\\\\\\\B\\\" \\\\{x\\\\} ?\"", "a title is listed as the letters the store sent");
    doc_hides("Not listed", "a set whose id is not a plain name is left out");
    hp_emit("follow.0");
    hp_eq_str(fake_store_followed(), "https://store.example/sets/home/firmware.json", "the listed row follows its own set");

    fake_store_refuse_follow("the origin \"x\" \\ is not trusted");
    hp_emit("follow.0");
    hp_check(hp_state_parses(), "a note quoting a reason parses: %s", hp_state() ? hp_state() : "(none)");
    note_has("the origin \"x\" \\ is not trusted", "and shows the reason as given");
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
    when_the_catalogue_is_odd();
    when_the_image_has_no_store();
    a_fixture_from_disk();

    when_this_image_cannot_hold_plugins();
    what_the_board_holds();
    what_this_image_links();
    asking_for_one();
    a_push_that_is_arriving();
    a_request_nobody_answered();
    an_update_nobody_answered();
    when_the_board_refuses_an_ask();
    removing_one();
    removing_the_one_that_is_open();
    when_the_board_refuses_a_removal();
    a_tap_on_a_row_that_has_moved();
    every_control_is_big_enough_to_hit();
    a_full_board_still_lists_every_set();
    a_long_title_is_whole_or_says_it_is_cut();
    the_stores_words_stay_text();

    return hp_done("plugin-manager");
}
