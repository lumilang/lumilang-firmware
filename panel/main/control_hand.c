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

static struct { bool down, by_hand; uint32_t last_ms; } s_press;
/* On in every image built by ESP-IDF; off in the emulator's (PANEL_SIM) and on the host tiers, whose taps are a hand until HANDGATE. */
#if PANEL_SIM || !defined(ESP_PLATFORM)
static bool s_gate;
#else
static bool s_gate = true;
#endif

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
