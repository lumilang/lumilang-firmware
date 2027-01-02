/* @req PLG-31
 * @req PLG-20
 * @req PLG-21
 *
 * The remote, without a speaker and without a task of its own.
 *
 *     python3 plugin/host/harness.py test sonos-remote
 *
 * This plugin is the reason PLG-31 exists: it owned a worker task, a binary
 * semaphore somebody gave to cut a two-second sleep short, a spinlock around a
 * snapshot and a dirty flag, and the semaphore was the single reason it could
 * not be rendered on a host at all. All four are gone. What this file checks
 * is that what replaced them behaves - that the work still happens, still off
 * the UI task, still one at a time, and that a tap arriving mid-poll is not
 * lost.
 *
 * The segment is dark on purpose. Nothing answers SSDP, which is the branch a
 * bench and the first minute after a power cut both take, and it needs no
 * fixture at all: three search rounds, no speaker, a screen that says so and
 * waits to be asked again. Every assertion below is about the shape of the
 * concurrency rather than about Sonos.
 */
#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

#define ZONEPLAYER_ST "urn:schemas-upnp-org:device:ZonePlayer:1"

static const char *note(void)
{
    return hp_state_str("note");
}

/* Run everything the runtime has, letting the UI task see each result.
 *
 * hp_settle() moves the workers; plug_tick() is what takes what they
 * published, and a poll loop that submits its next job from tick() needs both
 * in turn. Bounded, because "it never stops finding more to do" is a failure
 * worth reporting rather than a hang. */
static void drain(void)
{
    for (int i = 0; i < 8; i++) {
        int ms = hp_settle(30000);
        hp_check(ms >= 0, "the work in flight finishes");
        hp_tick();
        if (hp_tasks_pending() == 0) {
            return;
        }
    }
    hp_check(false, "the remote never stopped submitting work");
}

/* What a freshly opened remote says, and the only thing it may say when the
 * previous job's answer was dropped. */
static void status_starting(void)
{
    const char *n = hp_state_str("note");
    hp_check(n && !strcmp(n, "starting"),
             "a reopened remote starts from \"starting\" and asks again, "
             "rather than being handed the answer to a question somebody "
             "stopped asking (the panel said: %s)", n ? n : "(nothing)");
}

static void note_has(const char *needle, const char *what)
{
    const char *n = note();
    hp_check(n && strstr(n, needle), "%s (the panel said: %s)",
             what, n ? n : "(nothing)");
}

/* ------------------------------------------------------------------------ */

static void opening_it_starts_work_without_starting_a_task(void)
{
    fake_reset_all();
    hp_boot();

    hp_open("sonos-remote");
    hp_check(hp_state() == NULL,
             "opening renders the document with no state, as every app does");
    hp_eq_int(hp_tasks_pending(), 0,
              "and nothing is running yet: the runtime's worker does not exist "
              "until somebody submits work, so a set whose apps are never "
              "opened pays nothing for the pool");

    hp_tick();
    note_has("starting",
             "the first tick says so on the glass before it asks the network, "
             "rather than showing an empty remote for two seconds");
    hp_eq_int(hp_tasks_pending(), 1,
              "one task exists - the runtime's shared worker, not this "
              "plugin's, which is the whole of PLG-31");
    hp_eq_int(fake_ssdp_search_count(), 0,
              "and it has searched for nothing, because ticking the UI does "
              "not run a job: this is the second and a half a panel spends "
              "looking idle, and it is a state a test can stand in");
}

static void the_job_runs_off_the_ui_task_and_publishes(void)
{
    drain();

    hp_eq_int(fake_ssdp_search_count(), 3,
              "three SSDP rounds, because a playing speaker drops a quarter of "
              "its replies and the losses are independent per round");
    hp_eq_str(fake_ssdp_last_st(), ZONEPLAYER_ST,
              "for a ZonePlayer, which is what makes a Sonos a Sonos");
    hp_eq_int(fake_ssdp_last_timeout_ms(), 900,
              "900 ms a round: short and repeated, not one long wait");

    note_has("no Sonos in 3 rounds",
             "and the result reached the screen - published by the job, taken "
             "by tick(), with no lock and no dirty flag between them");
    hp_eq_int(hp_tasks_pending(), 0,
              "with the worker parked rather than spinning: an idle pool is "
              "not a suite that cannot settle");
}

static void a_dark_segment_is_not_asked_every_two_seconds(void)
{
    int before = fake_ssdp_search_count();
    for (int i = 0; i < 400; i++) {         /* 13 s of wakeups */
        hp_tick();
    }
    hp_eq_int(fake_ssdp_search_count(), before,
              "the wakeups keep arriving and the remote does not act on them: "
              "a search that answered nothing is not worth repeating against a "
              "dark segment until somebody asks");
}

static void a_tap_is_submitted_rather_than_signalled(void)
{
    int before = fake_ssdp_search_count();

    hp_emit("play");
    note_has("looking again",
             "any tap on a remote with no speaker is a request to look again");
    hp_eq_int(fake_ssdp_search_count(), before,
              "and it is submitted, not run: the tap does not block the UI "
              "task for three search rounds. There is nothing asleep to wake, "
              "which is the semaphore this plugin no longer has");

    drain();
    hp_eq_int(fake_ssdp_search_count(), before + 3,
              "and it searched again");
}

static void one_job_at_a_time_and_the_second_tap_is_not_lost(void)
{
    int before = fake_ssdp_search_count();

    hp_emit("play");          /* accepted: the worker is free */
    hp_emit("next");          /* refused: one in flight - and remembered */
    hp_eq_int(fake_ssdp_search_count(), before,
              "neither has run yet");

    drain();
    hp_eq_int(fake_ssdp_search_count(), before + 6,
              "two searches, not one and not three: the second tap was refused "
              "while the first was in flight - which is what bounds the pool - "
              "and offered again the moment that job published, rather than "
              "being dropped on the floor");
    hp_eq_int(hp_tasks_pending(), 0, "and the worker is parked again");
}

/* The result of a cancelled job is dropped, not delivered. @req PLG-31
 *
 * This one needs a second app in the set, because stop() is what handing the
 * screen to another app calls and a set of one has nowhere to hand it:
 *
 *     python3 plugin/host/harness.py test sonos-remote --with calculator
 *
 * Run without it the case is counted as skipped (hp_skip), not passed.
 */
static void a_stopped_plugins_job_delivers_nothing(void)
{
    fake_reset_all();
    if (!hp_open("calculator")) {
        hp_skip("compose with --with calculator to reach stop()");
        return;
    }

    hp_open("sonos-remote");
    hp_tick();                          /* submits the first poll */
    hp_eq_int(hp_tasks_pending(), 1, "a job is in flight");
    int before = fake_ssdp_search_count();

    /* Leave. This is the moment the bug class lives in: the job is on the
     * worker, the app is off the screen, and the answer is still coming. */
    hp_open("calculator");
    hp_eq_str(hp_active_id(), "calculator", "the calculator has the screen");

    drain();
    hp_eq_str(hp_active_id(), "calculator",
              "and it still has it: a job finishing does not put the app that "
              "submitted it back on the glass");
    hp_check(hp_state_str("track") == NULL,
              "and nothing of the remote's is on the screen - the state the "
              "calculator is drawing carries no track, because the result was "
              "dropped rather than delivered into an app that had left");

    hp_eq_int(fake_ssdp_search_count(), before + 1,
              "the job was not killed - it searched, because a job runs to "
              "completion and killing one inside a socket call is how a "
              "socket is leaked - but it spent one round instead of three: "
              "plug_publish() answering false is how it learned that nobody "
              "was waiting for it");

    /* And the answer is not sitting there waiting to be handed over the next
     * time this app is opened, which would be the same bug arriving late. */
    hp_open("sonos-remote");
    for (int i = 0; i < 200; i++) {     /* 6.6 s: three armed wakeups */
        hp_tick();
    }
    status_starting();
}

/* What a composed set spends on task stacks: one task for the whole set, the runtime's shared worker sized to the
 * largest job, whichever app submits first. The number is what was requested, which is what a device allocates.
 * Skipped like the test above when the set holds no second app. @req PLG-31 */
static void a_composed_set_creates_one_task(void)
{
    static const char *const APPS_IN_SET[] = {
        "sonos-remote", "calculator", "plugin-manager", "dlna-renderer",
    };
    int opened = 0;
    for (size_t i = 0; i < sizeof(APPS_IN_SET) / sizeof(APPS_IN_SET[0]); i++) {
        if (!hp_open(APPS_IN_SET[i])) {
            continue;
        }
        opened++;
        for (int k = 0; k < 4; k++) {
            hp_tick();
        }
        hp_settle(5000);
    }
    if (opened < 2) {
        hp_skip("compose the set with --with to measure it");
        return;
    }
    printf("  set of %d app(s): %d task(s), %llu bytes of stack requested\n",
           opened, hp_tasks_created(), (unsigned long long) hp_task_stack_bytes());
    hp_eq_int(hp_tasks_created(), 1,
              "a composed set creates one task, not one per app");
}

/* ------------------------------------------------------------------------ *
 * Driven by the recording.
 * @req PLAB-7
 *
 * Everything above is about the shape of the concurrency and needs no fixture.
 * These two are the other half: the plugin driven by what a real speaker
 * actually said, replayed through the doubles out of
 * plugin/host/fixtures/sonos-remote/ - the redacted copy of the captures
 * OWNER/reference-implementations took off a SYMFONISK Bookshelf at
 * 958d3a0, with the five devices, their addresses and the room names mapped
 * consistently by tools/redact.py.
 *
 * Not one expected value is written in this file. Each is read back out of the
 * recording that produced it, so the assertion is "the panel concluded what
 * the speaker said" and not "the panel said Zöne 1". That distinction is what
 * `redact.py reredact` exists to enforce: it maps the committed fixtures onto
 * a second, different mapping, and a test tuned to the placeholder values
 * fails there while a test tuned to the structure does not.
 */

/* Read one value out of a fixture, between two literal markers. The DIDL
 * inside <TrackMetaData> is escaped, so its markers are the escaped ones -
 * which is the double escaping this plugin exists to get right. */
static bool fixture_between(const char *file, const char *open_tag,
                            const char *close_tag, char *out, size_t n)
{
    static char buf[16384];
    char path[512];
    snprintf(path, sizeof(path), "%s/sonos-remote/%s", fake_fixture_dir(), file);
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    size_t got = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[got] = '\0';

    const char *a = strstr(buf, open_tag);
    if (!a) {
        return false;
    }
    a += strlen(open_tag);
    const char *b = strstr(a, close_tag);
    if (!b) {
        return false;
    }
    size_t len = (size_t) (b - a);
    if (len >= n) {
        len = n - 1;
    }
    memcpy(out, a, len);
    out[len] = '\0';
    return true;
}

static bool fixture_tag(const char *file, const char *tag, char *out, size_t n)
{
    char o[64], c[64];
    snprintf(o, sizeof(o), "<%s>", tag);
    snprintf(c, sizeof(c), "</%s>", tag);
    return fixture_between(file, o, c, out, n);
}

/* Point the doubles at the recording and hand the plugin the SSDP hit a
 * speaker would have answered with.
 *
 * The address and the UUID come out of the description rather than out of this
 * file: on a Sonos <friendlyName> is "<address> - <model> - <uuid>", so the
 * recording states where it was taken and this scripts the search from that.
 *
 * `transport` is which capture answers /AVTransport/Control, because that is
 * the difference between the two cases below.
 *
 * What is NOT here is a recorded SSDP response, because there is none - not in
 * this tree and not in the reference. capture_fixtures.py records SOAP and the
 * description; ssdp_probe.py measures which zones answer and keeps no reply.
 * So discovery is *scripted* here, not replayed, and that is said out loud
 * rather than dressed up: fake_ssdp_add_hit() is a test writing a hit, and the
 * only honest way to change that is to run an M-SEARCH against a real speaker
 * and keep the datagram.
 */
static void from_the_recording(const char *transport)
{
    char udn[96], friendly[160], addr[64], loc[256], usn[192];

    hp_check(fixture_tag("device_description.xml", "UDN", udn, sizeof(udn)),
             "the recording carries a device description with a UDN");
    hp_check(fixture_tag("device_description.xml", "friendlyName",
                         friendly, sizeof(friendly)),
             "and the description names the device");
    snprintf(addr, sizeof(addr), "%.*s", (int) strcspn(friendly, " "), friendly);
    snprintf(loc, sizeof(loc), "http://%s:1400/xml/device_description.xml", addr);
    snprintf(usn, sizeof(usn), "%s::%s", udn, ZONEPLAYER_ST);

    fake_ssdp_add_hit(loc, usn);
    fake_https_fixture("/xml/device_description.xml",
                       "sonos-remote/device_description.xml");
    fake_https_fixture("/DeviceProperties/Control",
                       "sonos-remote/DeviceProperties.GetZoneAttributes.xml");
    fake_https_fixture("/ZoneGroupTopology/Control",
                       "sonos-remote/ZoneGroupTopology.GetZoneGroupState.xml");
    fake_https_fixture("/RenderingControl/Control",
                       "sonos-remote/RenderingControl.GetVolume.xml");
    fake_https_fixture("/AVTransport/Control", transport);
}

static void a_recorded_speaker_is_found_named_and_playing(void)
{
    /* The segment above was dark and the remote stopped asking. Now something
     * answers, and a tap is how a person says "look again" - which is the
     * same path this suite already established and the reason no re-open is
     * needed to get here. */
    fake_reset_all();
    from_the_recording("sonos-remote/AVTransport.GetPositionInfo.xml");

    hp_emit("play");
    drain();

    hp_eq_int(fake_ssdp_search_count(), 1,
              "one search round, not three: a speaker that answers is found "
              "in the first, and the three-round retry is the dark segment's "
              "path rather than everybody's");

    char want[128];
    hp_check(fixture_tag("DeviceProperties.GetZoneAttributes.xml",
                         "CurrentZoneName", want, sizeof(want)),
             "the recording says what the zone is called");
    hp_eq_str(hp_state_str("zone"), want,
              "and the panel shows that room name - which is the point of "
              "GetZoneAttributes over friendlyName, because the description's "
              "friendly name is an address and a model number");

    hp_check(fixture_between("AVTransport.GetPositionInfo.xml",
                             "&lt;dc:title&gt;", "&lt;/dc:title&gt;",
                             want, sizeof(want)),
             "the recording carries a track title, escaped inside the DIDL "
             "that is itself escaped inside <TrackMetaData>");
    hp_eq_str(hp_state_str("track"), want,
              "and the panel shows it, which means both levels of escaping "
              "were undone in the right order");

    hp_check(fixture_tag("RenderingControl.GetVolume.xml", "CurrentVolume",
                         want, sizeof(want)),
             "the recording carries the volume the speaker reported");
    hp_eq_str(hp_state_str("voltxt"), want,
              "and the panel shows that number");

    /* What this case deliberately does not assert, and why it cannot.
     *
     * A Sonos puts GetPositionInfo, GetTransportInfo and GetMediaInfo on one
     * control URL, and GetVolume and GetMute on another; the action is in the
     * SOAPACTION header. fake_cap_https matches on the URL alone
     * (strstr(url, rule->match)), so GetTransportInfo here is answered with
     * GetPositionInfo's capture and GetMute with GetVolume's - a mock handing
     * back a recording for a request that was never made, which is exactly
     * what PLAB-8 exists to forbid.
     *
     * It happens to be harmless in this direction: the plugin looks for
     * <CurrentTransportState> and <CurrentMute>, does not find them in the
     * wrong reply, and leaves both values alone. That is luck, not design, and
     * it is why "playing" and "muted" are not asserted here. The double
     * already records the header (fake_https_last_header()); matching on it is
     * what would make these assertable.
     */
    hp_check(fake_https_last_header() != NULL,
             "the double did record the SOAPACTION the plugin sent, so the key "
             "a request-matching mock would need is already in its hands");
}

/* A refusal that a real speaker actually produced (PLAB-10).
 *
 * fault.SetVolume.xml is what the speaker answered when the reference's
 * capture script asked it for volume 999: HTTP 500 carrying a UPnP 402. It is
 * the hardest kind of fixture to invent honestly and the easiest to leave out
 * of a recording, and PLAB-8 is explicit that a recording that kept only the
 * successful exchanges has recorded a service that does not exist.
 */
static void a_recorded_refusal_reaches_the_glass(void)
{
    /* Same speaker, same recording, and every transport call now answered
     * with what it said when it refused. */
    fake_reset_all();
    from_the_recording("sonos-remote/fault.SetVolume.xml");

    hp_emit("play");
    drain();

    char code[32], want[128];
    hp_check(fixture_tag("fault.SetVolume.xml", "errorCode", code, sizeof(code)),
             "the recorded refusal carries a UPnP error code");
    snprintf(want, sizeof(want), "UPnP %s", code);
    note_has(want,
             "and the panel says which refusal it was, in the words PLG-16 "
             "asks for: a remote that goes blank on a fault tells the person "
             "in front of it nothing");

    hp_check(fixture_tag("DeviceProperties.GetZoneAttributes.xml",
                         "CurrentZoneName", want, sizeof(want)),
             "the recording says what the zone is called");
    hp_eq_str(hp_state_str("zone"), want,
              "and the remote is still up with the zone it found: a speaker "
              "that refuses everything is reachable, and the screen that "
              "reports the refusal is not an error screen");

    hp_eq_int(hp_tasks_pending(), 0,
              "with the worker parked, because a fault is an answer and not a "
              "job that never finished");
}

/* A track's title is a stranger's: quotes, a backslash and a byte that is not UTF-8 stay text. @req SEC-30 */
static void a_track_title_stays_text(void)
{
    fake_reset_all();
    from_the_recording("sonos-remote/AVTransport.GetPositionInfo.xml");
    fake_https_reply("/AVTransport/Control",
                     "<TrackMetaData>&lt;dc:title&gt;A\",\"vol\":7,\\ \xff B&lt;/dc:title&gt;</TrackMetaData>");
    hp_emit("play");
    drain();
    hp_check(hp_state_parses(), "the state with this title parses: %s", hp_state() ? hp_state() : "(none)");
    hp_eq_str(hp_state_str("track"), "A\",\"vol\":7,\\ ? B", "the screen shows the title as letters");
    hp_check(!strstr(hp_state(), ",\"vol\":7"), "the title added no member to the state");
}

int main(void)
{
    opening_it_starts_work_without_starting_a_task();
    the_job_runs_off_the_ui_task_and_publishes();
    a_dark_segment_is_not_asked_every_two_seconds();
    a_tap_is_submitted_rather_than_signalled();
    one_job_at_a_time_and_the_second_tap_is_not_lost();
    a_stopped_plugins_job_delivers_nothing();
    a_recorded_speaker_is_found_named_and_playing();
    a_recorded_refusal_reaches_the_glass();
    a_track_title_stays_text();
    a_composed_set_creates_one_task();
    return hp_done("sonos-remote");
}
