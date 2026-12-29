/* @req SEC-63
 *
 * Who made a press, and which steps need a person. The published build asks always; the emulator build (-DPANEL_SIM=1)
 * counts the bench's taps as a hand until the gate is switched on.
 *
 *     cc -Wall -Wextra -Werror -DPANEL_SIM=0 -o test_control_hand test_control_hand.c ../main/control_hand.c -I../main
 *     cc -Wall -Wextra -Werror -DPANEL_SIM=1 -o test_control_hand_sim test_control_hand.c ../main/control_hand.c -I../main
 */
#include <stdio.h>

#include "control_hand.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* The steps a person must be at the panel for, one per kind of question: delete, change the server, change the network,
 * change where updates come from, grant access. */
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
};

static void a_finger(void)
{
    hand_press_note(true, false);
    hand_press_note(false, false);
}

static void a_remote_tap(void)
{
    hand_press_note(true, true);
    hand_press_note(false, true);
}

static void each_step(int expect_taken, const char *who)
{
    char said[128];
    for (unsigned index = 0; index < sizeof STEPS / sizeof STEPS[0]; index++) {
        snprintf(said, sizeof said, "%s: %s %s", who, STEPS[index], expect_taken ? "is taken" : "is refused");
        ok(hand_verb_admitted(STEPS[index]) == (bool) expect_taken, said);
    }
}

int main(void)
{
    for (unsigned index = 0; index < sizeof STEPS / sizeof STEPS[0]; index++) ok(hand_verb_needs_hand(STEPS[index]), STEPS[index]);
    for (unsigned index = 0; index < sizeof OPEN / sizeof OPEN[0]; index++) ok(!hand_verb_needs_hand(OPEN[index]), OPEN[index]);
    ok(!hand_verb_needs_hand(NULL), "no verb needs a hand");

#if PANEL_SIM
    ok(!hand_gate_on(), "the emulator build starts with the gate off");
    a_remote_tap();
    each_step(1, "emulator, gate off, remote tap");
    hand_gate_set(true);
#else
    ok(hand_gate_on(), "a published build starts with the gate on");
#endif
    a_finger();
    each_step(1, "a finger");
    a_remote_tap();
    each_step(0, "a remote tap");
    for (unsigned index = 0; index < sizeof OPEN / sizeof OPEN[0]; index++) ok(hand_verb_admitted(OPEN[index]), OPEN[index]);
    a_finger();
    each_step(1, "a finger after a remote tap");

    /* A stroke in flight is the channel's whole: a finger laid on it, or one that ends it, does not change whose it was. */
    hand_press_note(true, true);
    hand_press_note(true, true);
    hand_press_note(true, false);   /* the stroke pauses and the hardware's own sample is read */
    each_step(0, "a remote press that a read of the hardware followed");
    hand_press_note(false, false);
    each_step(0, "... and its release read by the hardware");
    a_finger();
    each_step(1, "the next finger");

    /* A finger down first, then the channel's stroke takes the pointer: the press is no longer by hand. */
    hand_press_note(true, false);
    each_step(1, "a finger down");
    hand_press_note(true, true);
    each_step(0, "a finger the channel took over");
    hand_press_note(false, true);
    a_finger();

    /* A key is a person; a remote tap after it is not. */
    a_remote_tap();
    each_step(0, "before a key");
    hand_key_note();
    each_step(1, "a key");
    a_remote_tap();
    each_step(0, "a remote tap after a key");

    hand_gate_set(false);
    each_step(1, "the gate switched off (the emulator's bench)");
    hand_gate_set(true);
    each_step(0, "the gate switched on again");

    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
