/* @req SEC-63 */
#include "control_hand.h"

#include <string.h>

/* Every step of the panel's own screens that deletes something, changes where the panel listens or whom it follows, or
 * grants access. A name ending in a dot is a prefix. test_hand_verbs.py holds this list to the screens' verbs. */
static const char *const NEEDS_HAND[] = {
    "sys.server.forget",      /* asks 'Forget server?': a question a remote party opened would wait for one press by hand */
    "sys.server.forget_go",   /* erases the login and the server, then restarts */
    "sys.server.hand",        /* opens the address field, likewise */
    "sys.server.type",        /* a typed address: the server this panel will follow */
    "sys.wifi.pick.",         /* a network chosen from the scan */
    "sys.wifi.other",         /* opens the name field of a hidden network, likewise */
    "sys.wifi.name",          /* the name typed: the network the next step joins */
    "sys.wifi.join",          /* the password field's submit: the panel joins that network */
    "sys.source",             /* where firmware updates come from */
    "sys.channel_dev",        /* the developer release channel */
    "sys.channel_unpin",      /* leaves the pinned image */
    "network.allow",          /* an app's network access */
    "local.toggle",           /* the panel's own web page */
};

static struct { bool down, by_hand; uint32_t last_ms; } s_press;
/* On in every build, whichever platform: a board image, the phone app's compile of panel/main. Off only where a test build says so
 * and its taps count as a hand until HANDGATE: the emulator (PANEL_SIM) and the host tier that boots panel/main (HAND_GATE_OFF). */
#if PANEL_SIM || HAND_GATE_OFF
static bool s_gate;
#else
static bool s_gate = true;
#endif

static bool (*s_channel_asks)(void);
void hand_channel_asks(bool (*asks)(void)) { s_channel_asks = asks; }

void hand_press_note(bool down, bool injected, uint32_t now_ms)
{
    if (down && !s_press.down) s_press.by_hand = true;
    if (injected) s_press.by_hand = false;
    if (down || s_press.down) s_press.last_ms = now_ms;
    s_press.down = down;
}

void hand_key_note(uint32_t now_ms)
{
    s_press.by_hand = true;
    s_press.last_ms = now_ms;
}

bool hand_press_by_hand(uint32_t now_ms)
{
    return s_press.by_hand && (s_press.down || now_ms - s_press.last_ms <= HAND_PRESS_MS);
}

static bool starts(const char *verb, const char *prefix)
{
    return !strncmp(verb, prefix, strlen(prefix));
}

static bool app_lists(const char *verb, const hand_app_t *app)
{
    for (unsigned index = 0; app && app->verbs && app->verbs[index]; index++) {
        if (starts(verb, app->verbs[index])) return true;
    }
    return false;
}

bool hand_verb_needs_hand(const char *verb, const hand_app_t *app)
{
    if (!verb) return false;
    if (app_lists(verb, app)) return true;
    if (!strcmp(verb, "sys.channel") && s_channel_asks && s_channel_asks()) return true;   /* only when it asks, not when it returns to Production */
    for (unsigned index = 0; index < sizeof NEEDS_HAND / sizeof NEEDS_HAND[0]; index++) {
        size_t length = strlen(NEEDS_HAND[index]);
        if (NEEDS_HAND[index][length - 1] == '.' ? starts(verb, NEEDS_HAND[index]) : !strcmp(verb, NEEDS_HAND[index])) return true;
    }
    return false;
}

bool hand_verb_admitted(const char *verb, const hand_app_t *app, bool local, const char *from, uint32_t now_ms)
{
    if (!s_gate || !hand_verb_needs_hand(verb, app)) return true;
    bool own = app_lists(verb, app) && app->own_view && *app->own_view;
    return (local || own) && hand_press_by_hand(now_ms) && !(from && !strcmp(from, HAND_SCRIPT_FROM));
}

void hand_gate_set(bool on) { s_gate = on; }
bool hand_gate_on(void) { return s_gate; }
