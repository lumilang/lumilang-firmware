/* @req SEC-63 */
#include "control_hand.h"

#include <string.h>

/* Every step of the panel's own screens that deletes something, changes where the panel listens or whom it follows, or
 * grants access. A name ending in a dot is a prefix. test_hand_verbs.py holds this list to the screens' verbs. */
static const char *const NEEDS_HAND[] = {
    "sys.server.forget_go",   /* erases the login and the server, then restarts */
    "sys.server.type",        /* a typed address: the server this panel will follow */
    "sys.wifi.pick.",         /* a network chosen from the scan */
    "sys.wifi.join",          /* the password field's submit: the panel joins that network */
    "sys.source",             /* where firmware updates come from */
    "sys.channel_dev",        /* the developer release channel */
    "sys.channel_unpin",      /* leaves the pinned image */
    "network.allow",          /* an app's network access */
    "local.toggle",           /* the panel's own web page */
};

static struct { bool down, by_hand; } s_press = { false, true };
#if PANEL_SIM
static bool s_gate;
#else
static bool s_gate = true;
#endif

void hand_press_note(bool down, bool injected)
{
    if (down && !s_press.down) s_press.by_hand = true;
    if (injected) s_press.by_hand = false;
    s_press.down = down;
}

void hand_key_note(void)
{
    s_press.by_hand = true;
}

bool hand_press_by_hand(void)
{
    return s_press.by_hand;
}

bool hand_verb_needs_hand(const char *verb)
{
    if (!verb) return false;
    for (unsigned index = 0; index < sizeof NEEDS_HAND / sizeof NEEDS_HAND[0]; index++) {
        size_t n = strlen(NEEDS_HAND[index]);
        if (NEEDS_HAND[index][n - 1] == '.' ? !strncmp(verb, NEEDS_HAND[index], n) : !strcmp(verb, NEEDS_HAND[index])) return true;
    }
    return false;
}

bool hand_verb_admitted(const char *verb)
{
    return !s_gate || s_press.by_hand || !hand_verb_needs_hand(verb);
}

void hand_gate_set(bool on) { s_gate = on; }
bool hand_gate_on(void) { return s_gate; }
