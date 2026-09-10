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
 * The segment is dark on purpose. Nothing answers on 8001 and nothing answers
 * SSDP, which needs no fixture and is what a bench looks like. Every assertion
 * below is about the shape of the concurrency rather than about Samsung.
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
        printf("  (skipped: compose the set with --with to measure it)\n");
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

int main(void)
{
    opening_it_starts_no_task_of_its_own();
    the_search_runs_off_the_ui_task_and_publishes();
    the_cadence_is_plug_every_not_every_frame();
    a_tap_is_submitted_rather_than_queued_in_the_os();
    three_fast_taps_and_none_is_lost();
    waking_a_tv_it_has_never_met();
    control_channel_verbs();
    what_a_composed_set_spends_on_stacks();
    return hp_done("samsung-tv");
}
