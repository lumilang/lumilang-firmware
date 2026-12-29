/* @req SEC-63
 *
 * Who made a press, and which steps need a person. The published build (ESP_PLATFORM, no PANEL_SIM) asks always; the emulator build (-DPANEL_SIM=1)
 * counts the bench's taps as a hand until the gate is switched on.
 *
 *     cc -Wall -Wextra -Werror -DESP_PLATFORM=1 -DPANEL_SIM=0 -o test_control_hand test_control_hand.c ../main/control_hand.c -I../main
 *     cc -Wall -Wextra -Werror -DPANEL_SIM=1 -o test_control_hand_sim test_control_hand.c ../main/control_hand.c -I../main
 */
#include <stdio.h>

#include "control_hand.h"

static int fails, checks;
static uint32_t now;   /* the tick: every call below moves it on */

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* One kind of question each: delete, change the server, change the network, where updates come from, grant access. */
static const char *const STEPS[] = {
    "sys.server.forget_go", "sys.server.type", "sys.wifi.pick.0", "sys.wifi.pick.17", "sys.wifi.join", "sys.source",
    "sys.channel_dev", "sys.channel_unpin", "network.allow", "local.toggle",
};
/* Taps that stay open to the control channel, normal designs included. */
static const char *const OPEN[] = {
    "sys.server.forget", "sys.server.forget_cancel", "sys.server.hand", "sys.server.again", "sys.server.back",
    "sys.server.skip", "sys.server.leave", "sys.server", "sys.wifi", "sys.wifi.other", "sys.wifi.name", "sys.wifi.back",
    "sys.restart", "sys.channel", "sys.channel_cancel", "sys.ota_check", "sys.fps", "sys.home", "sys.back",
    "sys.settings", "sys.touchtest", "network.deny", "remote.pair", "light.on", "app.next", "", "sys.wifi.pic",
    "get.x", "del.x", "rm.x", "follow.x", "ask.x",
};
/* The plugin manager's own screen: install, remove, follow a channel. */
static const char *const MANAGER[] = { "get.clock", "del.clock", "rm.clock", "follow.stable" };
static const char *const MANAGER_LIST[] = { "get.", "del.", "rm.", "follow.", NULL };   /* plugin_manager.c's hand_verbs */
static const char *const OTHER_LIST[] = { "other.", NULL };

static void a_finger(void)
{
    now += 200;
    hand_press_note(true, false, now);
    now += 80;
    hand_press_note(false, false, now);
}

static void a_remote_tap(void)
{
    now += 200;
    hand_press_note(true, true, now);
    now += 80;
    hand_press_note(false, true, now);
}

static void each_step(int expect_taken, const char *who)
{
    char said[128];
    for (unsigned index = 0; index < sizeof STEPS / sizeof STEPS[0]; index++) {
        snprintf(said, sizeof said, "%s: %s %s", who, STEPS[index], expect_taken ? "is taken" : "is refused");
        ok(hand_verb_admitted(STEPS[index], NULL, "x", now) == (bool) expect_taken, said);
    }
    for (unsigned index = 0; index < sizeof MANAGER / sizeof MANAGER[0]; index++) {
        snprintf(said, sizeof said, "%s: the manager's %s %s", who, MANAGER[index], expect_taken ? "is taken" : "is refused");
        ok(hand_verb_admitted(MANAGER[index], MANAGER_LIST, "x", now) == (bool) expect_taken, said);
    }
}

int main(void)
{
    for (unsigned index = 0; index < sizeof STEPS / sizeof STEPS[0]; index++) ok(hand_verb_needs_hand(STEPS[index], NULL), STEPS[index]);
    for (unsigned index = 0; index < sizeof OPEN / sizeof OPEN[0]; index++) {
        ok(!hand_verb_needs_hand(OPEN[index], NULL), OPEN[index]);
        ok(!hand_verb_needs_hand(OPEN[index], OTHER_LIST), "another app's verbs of those names stay open");
    }
    for (unsigned index = 0; index < sizeof MANAGER / sizeof MANAGER[0]; index++) {
        ok(hand_verb_needs_hand(MANAGER[index], MANAGER_LIST), MANAGER[index]);
        ok(!hand_verb_needs_hand(MANAGER[index], OTHER_LIST), "the same verb in another app stays open");
    }
    ok(!hand_verb_needs_hand(NULL, NULL), "no verb needs a hand");

#if PANEL_SIM
    ok(!hand_gate_on(), "the emulator build starts with the gate off");
    a_remote_tap();
    each_step(1, "emulator, gate off, remote tap");
    hand_gate_set(true);
#else
    ok(hand_gate_on(), "a published build starts with the gate on");
#endif
    each_step(0, "before any press");
    a_finger();
    each_step(1, "a finger");
    now += HAND_PRESS_MS + 1;
    each_step(0, "an event long after the last press (a script's emit)");
    a_remote_tap();
    each_step(0, "a remote tap");
    for (unsigned index = 0; index < sizeof OPEN / sizeof OPEN[0]; index++) ok(hand_verb_admitted(OPEN[index], NULL, "x", now), OPEN[index]);
    a_finger();
    each_step(1, "a finger after a remote tap");

    /* A stroke in flight is the channel's whole: a finger laid on it, or one that ends it, does not change whose it was. */
    now += 200;
    hand_press_note(true, true, now);
    hand_press_note(true, true, now + 10);
    hand_press_note(true, false, now + 20);   /* the stroke pauses and the hardware's own sample is read */
    each_step(0, "a remote press that a read of the hardware followed");
    hand_press_note(false, false, now + 30);
    each_step(0, "... and its release read by the hardware");
    a_finger();
    each_step(1, "the next finger");

    /* A finger down first, then the channel's stroke takes the pointer: the press is no longer by hand. */
    now += 200;
    hand_press_note(true, false, now);
    each_step(1, "a finger down");
    hand_press_note(true, true, now + 10);
    each_step(0, "a finger the channel took over");
    hand_press_note(false, true, now + 20);
    a_finger();

    /* A key is a person; a remote tap after it is not. */
    a_remote_tap();
    each_step(0, "before a key");
    now += 10;
    hand_key_note(now);
    each_step(1, "a key");
    a_remote_tap();
    each_step(0, "a remote tap after a key");

    /* A script's emit is never a person's, even in the middle of a finger's press. */
    a_finger();
    each_step(1, "a finger, before a script emits");
    for (unsigned index = 0; index < sizeof STEPS / sizeof STEPS[0]; index++) {
        ok(!hand_verb_admitted(STEPS[index], NULL, HAND_SCRIPT_FROM, now), STEPS[index]);
    }
    for (unsigned index = 0; index < sizeof MANAGER / sizeof MANAGER[0]; index++) {
        ok(!hand_verb_admitted(MANAGER[index], MANAGER_LIST, HAND_SCRIPT_FROM, now), MANAGER[index]);
    }
    ok(hand_verb_admitted("light.on", NULL, HAND_SCRIPT_FROM, now), "a script's other verbs stay open");
    ok(hand_verb_admitted("network.allow", NULL, NULL, now), "an event with no source is judged by the press alone");

    now += HAND_PRESS_MS + 1;
    hand_gate_set(false);
    each_step(1, "the gate switched off (the emulator's bench)");
    hand_gate_set(true);
    each_step(0, "the gate switched on again");

    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
