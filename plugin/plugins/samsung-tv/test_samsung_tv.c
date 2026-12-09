/* @req PLG-31
 * @req PLG-20
 * @req PLG-21
 *
 * The TV plugin's concurrency, without a TV.
 *
 *     python3 plugin/host/harness.py test samsung-tv
 *
 * This is the plugin that owned the most operating system of the five - a
 * task, a mutex, an eight-deep command queue and a dirty flag - and it is the
 * one whose migration cannot be checked by a render: its document is 83 nodes
 * against a 76-node ceiling, so it cannot be opened on a panel at all (#46)
 * and a before/after render compares two blank screens. That is nothing to do
 * with this change and is not fixed here. What is checked instead is the
 * thing that actually changed: what runs where, in what order, and what
 * happens to a tap that arrives while the worker is busy.
 *
 * The segment is dark on purpose for most of this file. Nothing answers on
 * 8001 and nothing answers SSDP, which needs no fixture and is what a bench
 * looks like; every assertion in that part is about the shape of the
 * concurrency rather than about Samsung. One test near the end (PLG-19) is
 * the exception on purpose: a real TV, once found, is a fixture worth
 * scripting.
 */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "fakes.h"
#include "hostplug.h"

static const char *status(void)
{
    return hp_state_str("status");
}

static void status_has(const char *needle, const char *what)
{
    const char *s = status();
    hp_check(s && strstr(s, needle), "%s (the panel said: %s)",
             what, s ? s : "(nothing)");
}

/* Run everything the runtime has, letting the UI task see each result.
 * hp_settle() moves the worker; plug_tick() is what takes what it published
 * and submits whatever was waiting behind it, so a queue of taps needs both in
 * turn. Bounded: "it never stops finding more to do" is a failure worth
 * reporting rather than a hang. */
static void drain(void)
{
    for (int i = 0; i < 16; i++) {
        int ms = hp_settle(60000);
        hp_check(ms >= 0, "the work in flight finishes");
        hp_tick();
        if (hp_tasks_pending() == 0) {
            return;
        }
    }
    hp_check(false, "the remote never stopped submitting work");
}

/* The control mailbox's own drain window (requirements/PLG-52.md's
 * 2026-09-11 note): cadence() while online is POLL_MS, 3 s - not one LVGL
 * pass - so a queued command waits that long before tick() ever looks at
 * the mailbox. Shared by both mailbox tests below, which differ only in
 * how many commands they queued first. */
static void advance_past_cadence_and_drain(void)
{
    hp_advance_ms(3000);
    drain();
}

/* ------------------------------------------------------------------------ */

static void opening_it_starts_no_task_of_its_own(void)
{
    fake_reset_all();
    hp_boot();

    /* The verb is claimed the instant init() runs - before this app has ever
     * been opened, because cap_control_register() happens in init(), not in
     * the first tick(). @req PLG-52 */
    hp_check(fake_control_feed("TV STATUS"),
              "TV STATUS is claimed before this plugin has ever been opened");
    hp_eq_int(fake_control_note_count(), 0,
              "and a fresh boot has nothing to say on the control strip yet");

    fake_control_feed("TV KEY power");
    hp_eq_int(fake_control_note_count(), 0,
              "a key sent before the panel has ever been open is refused, "
              "not queued - post()/plug_submit() are UI-task-only, and this "
              "plugin has never had a tick() to be one on");

    hp_open("samsung-tv");
    hp_eq_int(hp_tasks_pending(), 0,
              "opening starts nothing: the runtime's worker does not exist "
              "until somebody submits work, so an image carrying this plugin "
              "and never opening it pays no stack for it");

    hp_tick();
    status_has("looking for the TV",
               "the first tick says so on the glass before it asks the "
               "network");
    hp_eq_int(hp_tasks_pending(), 1,
              "and one task exists - the runtime's shared worker, not this "
              "plugin's, which is the whole of PLG-31");
    hp_eq_int(fake_ssdp_search_count(), 0,
              "with nothing searched for yet, because ticking the UI does not "
              "run a job");
}

static void the_search_runs_off_the_ui_task_and_publishes(void)
{
    drain();

    hp_eq_int(fake_ssdp_search_count(), 1,
              "one segment search, once the worker was given a turn");
    hp_eq_str(fake_ssdp_last_st(), "ssdp:all",
              "for everything, because a TV in standby does not announce "
              "itself as a TV");
    status_has("no Samsung TV found on this network",
               "and the result reached the screen - published by the job, "
               "taken by tick(), with no mutex and no dirty flag between them");
    hp_eq_int(hp_tasks_pending(), 0,
              "with the worker parked rather than spinning");
}

static void the_cadence_is_plug_every_not_every_frame(void)
{
    int before = fake_ssdp_search_count();

    for (int i = 0; i < 100; i++) {      /* 3.3 s of UI passes */
        hp_tick();
    }
    hp_eq_int(hp_tasks_pending(), 0,
              "three seconds of ticks submit nothing: with no address to probe "
              "the plugin asks the segment every thirty, and that number is "
              "plug_every()'s now rather than a wait on a queue receive");

    for (int i = 0; i < 1000; i++) {     /* 33 s: past the period */
        hp_tick();
    }
    hp_eq_int(hp_tasks_pending(), 1,
              "and exactly one pass is submitted once the period is up");

    drain();
    hp_eq_int(fake_ssdp_search_count(), before + 1,
              "which searched once, not once per frame");
}

static void a_tap_is_submitted_rather_than_queued_in_the_os(void)
{
    int before = fake_ssdp_search_count();

    hp_emit("search");
    hp_eq_int(fake_ssdp_search_count(), before,
              "a tap is submitted, not run: the UI task does not spend a "
              "segment search inside event()");

    drain();
    hp_eq_int(fake_ssdp_search_count(), before + 1, "and then it searched");
}

static void three_fast_taps_and_none_is_lost(void)
{
    int before = fake_ssdp_search_count();

    hp_emit("search");        /* submitted: the worker is free */
    hp_emit("search");        /* refused, and held on the UI task */
    hp_emit("search");        /* held behind it */
    hp_eq_int(fake_ssdp_search_count(), before, "none of them has run yet");

    drain();
    hp_eq_int(fake_ssdp_search_count(), before + 3,
              "all three ran, in turn. The eight-deep FreeRTOS queue became a "
              "list on the UI task, which needs no lock to hold it and loses "
              "nothing a queue would have kept");
    hp_eq_int(hp_tasks_pending(), 0, "and the worker is parked again");
}

static void waking_a_tv_it_has_never_met(void)
{
    hp_emit("wake");
    drain();
    status_has("no MAC known yet",
               "a panel that has never met the TV while it was on cannot wake "
               "it, and says which thing is missing rather than failing "
               "silently");
    hp_eq_int(fake_wol_send_count(), 0, "and no magic packet was sent");
}

/* The control-channel verbs, open but never paired and never online - the
 * state a bench with no mock TV is in for the rest of this suite. @req
 * PLG-52
 *
 * What this cannot exercise: an actual key reaching send_key() (needs a
 * paired, online TV, which needs the mock and lives in
 * test_samsung_loop.sh) and the mailbox actually being drained by tick()
 * (same reason). What it can, and what matters most about a line arriving
 * off the panel, is that a bad request never gets that far and never
 * crashes or hangs finding out. */
static void control_channel_verbs(void)
{
    hp_check(fake_control_feed("TVX") == false,
              "TVX is not TV: the match ends at a space or the end of the "
              "line, the same rule every registered verb gets");
    hp_check(fake_control_feed("TV BOGUS"),
              "an unrecognised TV subcommand is still claimed - it gets a "
              "usage line, not a fall-through to some other plugin's verb");

    hp_check(fake_control_feed("TV KEY not-a-real-key"),
              "an unknown key name does not crash looking it up");
    hp_eq_int(fake_control_note_count(), 0, "and nothing was sent");

    hp_check(fake_control_feed("TV LAUNCH not-a-real-app"),
              "neither does an unknown catalogue id");
    hp_eq_int(fake_control_note_count(), 0, "and nothing was launched");

    /* Open (from the first test in this file) but never paired: KEY_POWER
     * gets no special treatment here - see requirements/PLG-52.md for why a
     * control-channel key skips the view's two-tap arm entirely, guarded or
     * not. */
    fake_control_feed("TV KEY power");
    hp_eq_int(fake_control_note_count(), 0,
              "a key still needs pairing first, whether or not it is one "
              "KEYS.md marks as guarded on the view");

    /* Offline (the earlier search found no TV): LAUNCH does not need
     * pairing, but it does need a TV to answer. */
    fake_control_feed("TV LAUNCH 3201907018807");   /* Netflix, from APPS[] */
    hp_eq_int(fake_control_note_count(), 0,
              "and launching an app while the TV is not answering is "
              "refused the same way, not queued for when it might come back");

    hp_check(fake_control_feed("TV STATUS"),
              "STATUS itself never refuses - it is what a caller asks "
              "first to find out whether a key is worth sending");
}

/* A real TV's `/api/v2/` answer - see PLG-19.md for the real measurement
 * (1276 bytes) this 1264-byte fixture stands in for. Same shape as
 * mock_tv.py's device_info(), plus the extra fields a real set's firmware
 * carries and the mock's fixture never did (description, developerIP/Mode,
 * udn, firmwareVersion, an isSupport blob). Every identifying value (MAC,
 * UUIDs, address, name) is mock_tv.py's own placeholder convention or a
 * documentation-range value, not the real board's - built to the right
 * shape and size, not a capture. */
static const char *const REAL_DEVICE_INFO =
    "{\"device\": {\"FrameTVSupport\": \"false\", \"GamePadSupport\": \"true\", "
    "\"ImeSyncedSupport\": \"true\", \"Language\": \"de_DE\", \"OS\": \"Tizen\", "
    "\"PowerState\": \"on\", \"TokenAuthSupport\": \"true\", \"VoiceSupport\": \""
    "true\", \"countryCode\": \"DE\", \"description\": \"Samsung DTV RCR\", \"dev"
    "eloperIP\": \"0.0.0.0\", \"developerMode\": \"0\", \"duid\": \"uuid:mock0000"
    "-0000-0000-0000-00000000mock\", \"firmwareVersion\": \"Unknown\", \"id\": \""
    "uuid:mock0000-0000-0000-0000-00000000mock\", \"ip\": \"192.168.1.50\", \"mod"
    "el\": \"20_KANTM_UHD\", \"modelName\": \"QE65Q80CATXZG\", \"name\": \"Fernse"
    "her\", \"networkType\": \"wireless\", \"resolution\": \"3840x2160\", \"smart"
    "HubAgreement\": \"true\", \"type\": \"Samsung SmartTV\", \"udn\": \"uuid:moc"
    "k0000-0000-0000-0000-00000000mock\", \"wifiMac\": \"04:B9:E3:00:00:01\"}, \""
    "id\": \"uuid:mock0000-0000-0000-0000-00000000mock\", \"isSupport\": \"{\\\"D"
    "MP_DRM_PLAY\\\":\\\"false\\\",\\\"EDEN_available\\\":\\\"true\\\",\\\"FrameT"
    "VSupport\\\":\\\"false\\\",\\\"ImeSyncedSupport\\\":\\\"true\\\",\\\"TokenAu"
    "thSupport\\\":\\\"true\\\",\\\"remote_available\\\":\\\"true\\\",\\\"remote_"
    "fourDirections\\\":\\\"true\\\",\\\"remote_touchPad\\\":\\\"true\\\",\\\"rem"
    "ote_voiceControl\\\":\\\"true\\\",\\\"remote_shortcutId\\\":\\\"true\\\","
    "\\\"remote_conciergeMode\\\":\\\"true\\\"}\", \"name\": \"Fernseher\", \"rem"
    "ote\": \"1.0\", \"type\": \"Samsung SmartTV\", \"uri\": \"http://192.168.1.5"
    "0:8001/api/v2/\", \"version\": \"2.0.25\"}";

/* Shared by every test below that needs a real, online, unpaired TV rather
 * than the dark segment the rest of this suite runs against - a_real_tvs_
 * answer_is_not_too_large_to_recognize() below and a_second_queued_pair_tap_
 * does_not_undo_the_first() further down both open with exactly this, and
 * copycheck.py is right that a second paste is the wrong way to share it.
 *
 * Composed with another app (`--with sonos-remote`), a caller running after
 * a test that leaves this plugin's own control mailbox non-empty (by design
 * - a_command_left_queued_at_close_does_not_replay_on_reopen() above) hits
 * PLG-52's own documented cadence gate: cadence() is POLL_MS (3 s) once
 * online, so `search`'s own job can be left queued behind that stale
 * mailbox until a full cadence period passes, found writing this test.
 * advance_past_cadence_and_drain(), already this file's tool for exactly
 * that gate, replaces the bare search-and-drain every caller here used to
 * do inline - and needs `poll_state()` to have something to succeed
 * against once online, so RenderingControl1 is mocked too; nothing here
 * asserts on volume or mute. */
static void bring_television_online(const char *device_info)
{
    fake_reset_all();

    /* on_hit() (samsung_tv.c) takes the host out of the LOCATION header up
     * to ':' or '/'; the URN after it is never read. */
    fake_ssdp_add_hit("http://192.168.1.50:9197/dmr",
                       "uuid:mock0000-0000-0000-0000-00000000mock::"
                       "urn:schemas-upnp-org:device:MediaRenderer:1");
    fake_tcp_listen("192.168.1.50", 8001);
    fake_https_reply("/api/v2/", device_info);
    /* probe_apps() (go_online(), once apps_known is false) GETs this same
     * host under /api/v2/applications/<id> for every catalogued app; a
     * scripted 404 keeps it from reading "version" out of REAL_DEVICE_INFO's
     * own top-level field and misreporting the whole catalogue as
     * installed. "later rules win" (fake_cap_https.c) makes the more
     * specific match here beat the plain "/api/v2/" one above. */
    fake_https_reply("/api/v2/applications/", "{\"status\":404}");
    fake_https_reply("/upnp/control/RenderingControl1",
                      "<CurrentVolume>10</CurrentVolume>"
                      "<CurrentMute>0</CurrentMute>");

    hp_emit("search");
    advance_past_cadence_and_drain();
}

static void bring_a_real_tv_online(void)
{
    bring_television_online(REAL_DEVICE_INFO);
}

/* @req PLG-19 @req SEC-2. The name is the TV's own bytes and goes into the state as text, never as more of the state. */
static void a_television_name_is_text_in_state(void)
{
    bring_television_online("{\"device\":{\"modelName\":\"QE55\",\"name\":\"55\\\",\\\"canwake\\\":7,\\\\\",\"PowerState\":\"on\"}}");
    status_has("55\",\"canwake\":7,\\ is on", "a quote and a backslash in the name are part of the name");
    hp_check(!strstr(hp_state(), ",\"canwake\":7"), "the name added no member to the state");

    /* 30 ASCII bytes and then a two-byte letter: a cut at byte 31 would leave half of it. */
    bring_television_online("{\"device\":{\"modelName\":\"QE55\",\"name\":\"abcdefghijklmnopqrstuvwxyzabcd\xc3\xbc\",\"PowerState\":\"on\"}}");
    status_has("abcdefghijklmnopqrstuvwxyzabcd is on", "a long name is cut between letters");
    bring_a_real_tv_online();   /* what the tests after this one start from */
}

/* PLG-19's real bug: a real TV's `/api/v2/` answer is bigger than the mock's,
 * and tv_info()'s buffer used to be sized to the mock. This is the segment
 * lighting up for once - one scripted SSDP hit, one open port, one fixture -
 * to prove the regression on the one path that actually broke, not just the
 * buffer size in isolation. */
static void a_real_tvs_answer_is_not_too_large_to_recognize(void)
{
    bring_a_real_tv_online();

    status_has("Fernseher is on",
               "a real TV's ~1264-byte /api/v2/ response - bigger than the "
               "1024-byte buffer this used to refuse as too-large, and "
               "bigger than mock_tv.py's own ~727-byte fixture, which is "
               "why this never failed before a real board hit it - is "
               "parsed and the TV recognized as on");
}

/* PLG-52's 2026-09-11 fix: the control-channel mailbox went from one slot,
 * last-write-wins, to a small bounded queue - see requirements/PLG-52.md's
 * dated note for why. TV LAUNCH needs no pairing (unlike TV KEY), so this
 * is the one control-channel command that can reach PH_ONLINE with fakes
 * alone, no mock TV needed - the gap control_channel_verbs()'s own comment
 * names ("the mailbox actually being drained by tick()... lives in
 * test_samsung_loop.sh") turns out to be narrower than it read: true for a
 * KEY, not for a LAUNCH.
 *
 * Deliberately run straight after a_real_tvs_answer_is_not_too_large_to_
 * recognize() rather than re-driving the TV online itself: this plugin's
 * offline-to-online transition is a one-way trip this suite already spends
 * once, and re-emitting "search" against an already-online s_tv takes a
 * different, untested path through periodic()/find_tv() that is not what
 * this test is about. Reusing the state that test already proved online is
 * the honest way to get there. */
static void a_burst_of_control_commands_is_not_lost(void)
{
    status_has("Fernseher is on",
               "still online from the previous test - this one adds no "
               "state of its own, just a burst of commands");

    int before = fake_https_call_count();

    /* Two distinct commands, fed back to back - standing in for two lines
     * arriving on a control-channel transport's own task inside one LVGL
     * pass, before tick() has run once to drain either. Pre-fix, the
     * second write silently clobbered the first in the single slot and
     * only Netflix's launch would ever have reached the TV. */
    hp_check(fake_control_feed("TV LAUNCH 3201907018807"),  /* Netflix */
              "the first command is queued, not refused");
    hp_check(fake_control_feed("TV LAUNCH 111299001912"),   /* YouTube */
              "and so is the second - the mailbox has room for both");
    hp_eq_int(fake_https_call_count(), before,
              "neither has actually launched yet: queued, not executed, "
              "until tick() drains the mailbox");

    /* PLG-31's plug_conc_due() gates s_active->api->tick() on the armed
     * cadence once a periodic wakeup exists (plug_every(), armed from this
     * plugin's very first tick) - "tick() ... already running every pass"
     * (PLG-52's own need text) turns out to hold only for a plugin that
     * arms nothing. Found while writing this test: the drain a control-
     * channel command actually waits for is bounded by cadence() (POLL_MS,
     * 3 s while online), not by one LVGL pass - a real correction to
     * PLG-52's own account, folded into its note. Advancing past it is
     * what a real MQTT burst gets for free simply by outliving 3 s on a
     * real clock; here it has to be said explicitly. */
    advance_past_cadence_and_drain();

    hp_eq_int(fake_https_call_count(), before + 2,
              "both commands reached cap_https_post() - the bounded "
              "mailbox kept both instead of the newer overwriting the "
              "older, which is what PLG-52's fix actually bought");
    const char *u0 = fake_https_url_at(before);
    const char *u1 = fake_https_url_at(before + 1);
    hp_check(u0 && strstr(u0, "3201907018807"),
              "Netflix's own launch request went out (got: %s)",
              u0 ? u0 : "(null)");
    hp_check(u1 && strstr(u1, "111299001912"),
              "and then YouTube's - in the order they were fed, not the "
              "reverse and not just the last one (got: %s)",
              u1 ? u1 : "(null)");
}

/* The other half of the same fix: CTRL_MBOX_MAX is 4, not unbounded, and a
 * command that would overflow it is refused loudly rather than clobbering
 * one still queued. The prior test proves 2 fit and drain in order; this
 * one proves the boundary itself - exactly 4 fit, a 5th is turned away, and
 * none of the 4 already queued is lost or corrupted by the attempt.
 *
 * fake_control_feed()'s bool only says the "TV" prefix was recognized, not
 * that the command was queued - cap_control_dispatch() returns true for
 * any well-formed TV line, refused or not (see fake_cap_control.c). The
 * observable signal for a refusal is cap_control_note() never being called
 * for it: tv_ctrl_launch() only notes a launch it actually queued, printing
 * "@@ERR ... control mailbox full, dropped" instead for one it did not (no
 * stdout capture exists at this tier, so the note count - already this
 * suite's refusal signal, e.g. opening_it_starts_no_task_of_its_own() -
 * stands in for reading that reply directly).
 *
 * fake_https_reset() up front, not a fresh "before" offset: MAX_CALLS (16)
 * is a fixed log, not a ring, and the two tests above this one already
 * spend several of its slots - nothing this test needs survives it, since
 * TV-online is samsung_tv.c's own state, not the https fake's. */
static void a_fifth_command_past_capacity_is_refused(void)
{
    fake_https_reset();
    int https_before = fake_https_call_count();
    int notes_before = fake_control_note_count();

    /* Four distinct apps, filling CTRL_MBOX_MAX before tick() ever drains
     * one - same "fed faster than drained" shape as the burst above, one
     * command wider. */
    hp_check(fake_control_feed("TV LAUNCH 3201910019365"), "1/4: Prime");
    hp_check(fake_control_feed("TV LAUNCH 3201901017640"), "2/4: Disney+");
    hp_check(fake_control_feed("TV LAUNCH 3201606009684"), "3/4: Spotify");
    hp_check(fake_control_feed("TV LAUNCH 3201807016597"), "4/4: Apple TV");
    hp_eq_int(fake_control_note_count(), notes_before + 4,
              "all four were actually queued, not just recognized as a TV "
              "line - each queued launch notes the control strip");

    /* A fifth, before tick() has run once: the mailbox is already full. */
    hp_check(fake_control_feed("TV LAUNCH 3201512006963"), /* Plex */
              "still recognized as a TV line - refusal is ctrl_mbox_push's "
              "job, not cap_control's dispatch");
    hp_eq_int(fake_control_note_count(), notes_before + 4,
              "but not queued: no fifth note, which is what "
              "\"@@ERR TV LAUNCH ...: control mailbox full, dropped\" "
              "means for a caller with no stdout to read");
    hp_eq_int(fake_https_call_count(), https_before,
              "and nothing has launched yet regardless - still queued, not "
              "executed, until tick() drains");

    advance_past_cadence_and_drain();

    hp_eq_int(fake_https_call_count(), https_before + 4,
              "exactly the four that fit reached cap_https_post() - not "
              "five, and not fewer: the refused fifth cost nothing and the "
              "four queued ones were not corrupted by the attempt");
    hp_check(fake_https_url_at(https_before) &&
              strstr(fake_https_url_at(https_before), "3201910019365"),
              "Prime went out first");
    hp_check(fake_https_url_at(https_before + 1) &&
              strstr(fake_https_url_at(https_before + 1), "3201901017640"),
              "then Disney+");
    hp_check(fake_https_url_at(https_before + 2) &&
              strstr(fake_https_url_at(https_before + 2), "3201606009684"),
              "then Spotify");
    hp_check(fake_https_url_at(https_before + 3) &&
              strstr(fake_https_url_at(https_before + 3), "3201807016597"),
              "then Apple TV, in the order they were queued");
    for (int i = https_before; i < https_before + 4; i++) {
        const char *u = fake_https_url_at(i);
        hp_check(!(u && strstr(u, "3201512006963")),
                  "and Plex, refused past capacity, never reached the TV "
                  "at all (slot %d: %s)", i, u ? u : "(null)");
    }
}

/* Found by /code-review on this PR: stop() clears s_pend[] (the comment
 * right above it in samsung_tv.c: "a queue of keys for a TV you have
 * walked away from is not a queue anybody wants played back when you
 * return") but, before this fix, left the control mailbox out of that
 * policy entirely - not a regression this PR introduced (the single-slot
 * s_ctrl_pending it replaced was never cleared here either), but this PR
 * does widen how much can now replay, 1 command to 4.
 *
 * Needs a second app to trigger stop() for real: plug.c's enter() only
 * calls it on an actual app switch (re-opening the same id is a no-op for
 * it), so this test degrades to a skip under CI's default `harness.py
 * test` sweep, the same guard what_a_composed_set_spends_on_stacks() uses
 * just above:
 *
 *     python3 plugin/host/harness.py test samsung-tv --with sonos-remote
 *
 * What it asserts is the mailbox's own occupancy, not a launch that
 * reached the TV, and that choice is load-bearing: post() hands the
 * command to the runtime's single shared worker (plug_submit(), or
 * s_pend[] when that worker is busy), so whether a replayed command's
 * https request actually goes out inside one test also depends on what
 * the other composed app is doing with that worker - measured here, it
 * did not, in both the fixed and the broken tree. Occupancy is the state
 * the bug is actually about and it is synchronous: refill the mailbox to
 * capacity and count how many fit. A stale entry that survived stop()
 * takes one of the four slots, so only three of four fresh commands are
 * accepted, and cap_control_note() (see a_fifth_command_past_capacity_is_
 * refused above for why the note count is this suite's refusal signal)
 * says so on the spot.
 */
static void a_command_left_queued_at_close_does_not_replay_on_reopen(void)
{
    if (!hp_open("sonos-remote")) {
        hp_skip("compose with --with sonos-remote to measure it");
        return;
    }
    hp_check(hp_open("samsung-tv") != NULL, "back on the TV app");
    hp_tick();

    hp_check(fake_control_feed("TV LAUNCH 3201512006963"), /* Plex */
              "one command queued while the app is open, not yet drained");

    hp_check(hp_open("sonos-remote") != NULL,
              "switching away runs stop() - the queued command should go "
              "with it, the same policy stop() already applies to s_pend[]");
    hp_check(hp_open("samsung-tv") != NULL, "back on the TV app");
    /* Exactly one tick, and no time advanced: tick()'s first pass after a
     * reopen only re-arms (it returns before the drain loop), so the
     * mailbox is probed below in the state stop() left it in, before
     * anything can drain it. */
    hp_tick();

    int notes_before = fake_control_note_count();
    fake_control_feed("TV LAUNCH 3201907018807");   /* Netflix  */
    fake_control_feed("TV LAUNCH 111299001912");    /* YouTube  */
    fake_control_feed("TV LAUNCH 3201910019365");   /* Prime    */
    fake_control_feed("TV LAUNCH 3201901017640");   /* Disney+  */
    hp_eq_int(fake_control_note_count(), notes_before + 4,
              "all four fresh commands fit, so the mailbox was empty when "
              "the app reopened - a Plex left over from before it closed "
              "would have taken a slot and had the fourth refused");
}

/* glass, 2026-09-12: a real-board pairing bug (see this PR's commit message
 * and body for the mechanism - handle_pair()'s own comment in samsung_tv.c
 * carries the short version). This reproduces the state-desync: a second
 * "Pair" tap queued behind one that already succeeded must not discard the
 * token it just won. */
static void a_second_queued_pair_tap_does_not_undo_the_first(void)
{
    bring_a_real_tv_online();

    /* The remote channel is reachable; no certificate pinned yet, same as a
     * TV nobody has paired with before. */
    static const uint8_t cert[32] = { 0xc1, 0xc2, 0xc3, 0xc4 };
    fake_ws_listen("192.168.1.50", 8002);
    fake_ws_set_cert(cert);    /* self-signed: only an explicit first use accepts it (#922) */

    /* Two "Pair" taps, back to back, before the worker has had a single
     * turn - the same "none of them is lost" shape as
     * three_fast_taps_and_none_is_lost() above, but for CMD_PAIR: the first
     * is submitted to the worker, the second has nowhere to run yet and
     * waits in s_pend[]. */
    hp_emit("pair");
    hp_emit("pair");

    /* The TV accepts the first (and, in this fixture, only) channel open
     * outright. */
    fake_ws_feed("{\"event\":\"ms.channel.connect\","
                 "\"data\":{\"token\":\"11111\"}}");

    drain();

    /* "paired with", not the weaker "pairing"==0 (which pre-fix PAIR_REFUSED
     * also satisfies): this is the one text chan_hello() writes only on an
     * actual TV_HELLO_CONNECT, so it is what actually discriminates the bug -
     * found reviewing this test, not writing it. */
    status_has("paired with", "the queued burst still ends up paired");
    const char *pin = fake_keep_peek("samsung-tv", "pin", NULL);
    hp_check(pin && strncmp(pin, "c1c2c3c4", 8) == 0,
             "the certificate seen on first use is the pin kept with the token "
             "(kept: %s)", pin ? pin : "(nothing)");
}

/* What a composed set spends on task stacks. @req PLG-31
 *
 * PLG-31's last acceptance line asks for this to be measured on a composed set
 * rather than asserted from the declared numbers, and to be measured before
 * and after rather than reasoned about. This is the driver for both: it opens
 * every app in the set and gives each one enough ticks to start whatever work
 * it starts, so every task that a set would ever create has been created by
 * the time it reads the total.
 *
 * Needs the set:
 *
 *     python3 plugin/host/harness.py test samsung-tv \
 *         --with sonos-remote --with plugin-manager --with dlna-renderer
 *
 * The number is what was requested, not a high-water mark - it is what a
 * device allocates, and what PLG-15's budget is spent in.
 */
static void what_a_composed_set_spends_on_stacks(void)
{
    static const char *const APPS_IN_SET[] = {
        "samsung-tv", "sonos-remote", "plugin-manager", "dlna-renderer",
    };
    fake_reset_all();

    int opened = 0;
    for (size_t i = 0; i < sizeof(APPS_IN_SET) / sizeof(APPS_IN_SET[0]); i++) {
        if (!hp_open(APPS_IN_SET[i])) {
            continue;
        }
        opened++;
        for (int k = 0; k < 4; k++) {
            hp_tick();          /* enough for the first tick to submit */
        }
        hp_settle(5000);
    }
    if (opened < 2) {
        hp_skip("compose the set with --with to measure it");
        return;
    }

    printf("  set of %d app(s): %d task(s), %llu bytes of stack requested\n",
           opened, hp_tasks_created(),
           (unsigned long long) hp_task_stack_bytes());
    hp_eq_int(hp_tasks_created(), 1,
              "a composed set of four apps creates one task, not one per "
              "plugin: the runtime's worker is shared, sized to the largest "
              "job, and created on the first submit anywhere in the image");
}

/* A TV names itself as it likes: the name stays text in the state, cut or not. @req SEC-30 */
static void a_television_name_stays_text(const char *name, const char *shown)
{
    char info[256];
    bring_a_real_tv_online();
    snprintf(info, sizeof info, "{\"device\":{\"modelName\":\"QE65\",\"PowerState\":\"on\",\"name\":\"%s\"}}", name);
    fake_https_reply("/api/v2/", info);
    fake_https_reply("/api/v2/applications/", "{\"status\":404}");
    hp_emit("search");
    advance_past_cadence_and_drain();
    hp_check(hp_state_parses(), "the state with this TV's name parses: %s", hp_state() ? hp_state() : "(none)");
    status_has(shown, "the screen shows the name the TV gave");
}

int main(void)
{
    opening_it_starts_no_task_of_its_own();
    the_search_runs_off_the_ui_task_and_publishes();
    the_cadence_is_plug_every_not_every_frame();
    a_tap_is_submitted_rather_than_queued_in_the_os();
    three_fast_taps_and_none_is_lost();
    waking_a_tv_it_has_never_met();
    control_channel_verbs();
    a_real_tvs_answer_is_not_too_large_to_recognize();
    a_television_name_is_text_in_state();
    a_burst_of_control_commands_is_not_lost();
    a_fifth_command_past_capacity_is_refused();
    a_command_left_queued_at_close_does_not_replay_on_reopen();
    a_second_queued_pair_tap_does_not_undo_the_first();
    a_television_name_stays_text("Den \\\"A\\\\B\\\" \xff TV", "Den \"A\\B\" ? TV is on");
    a_television_name_stays_text("Wohnzimmer-Fernseher-oben-Gast\xc3\xa9", "Wohnzimmer-Fernseher-oben-Gast is on");   /* its last letter does not fit */
    what_a_composed_set_spends_on_stacks();
    return hp_done("samsung-tv");
}
