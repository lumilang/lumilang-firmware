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
 * Run without it the case says so and passes over, rather than quietly
 * asserting nothing.
 */
static void a_stopped_plugins_job_delivers_nothing(void)
{
    fake_reset_all();
    if (!hp_open("calculator")) {
        printf("  (skipped: compose with --with calculator to reach stop())\n");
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

int main(void)
{
    opening_it_starts_work_without_starting_a_task();
    the_job_runs_off_the_ui_task_and_publishes();
    a_dark_segment_is_not_asked_every_two_seconds();
    a_tap_is_submitted_rather_than_signalled();
    one_job_at_a_time_and_the_second_tap_is_not_lost();
    a_stopped_plugins_job_delivers_nothing();
    return hp_done("sonos-remote");
}
