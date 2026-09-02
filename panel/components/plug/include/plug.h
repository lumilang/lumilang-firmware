#pragma once
/*
 * The plugin contract.
 *
 * This is the only core header a plugin includes, and everything a plugin may
 * do to the core is in it. A plugin that needs something not reachable from
 * here does not get a private arrangement with the core; it asks for a
 * capability by name and version, and the composer either satisfies that at
 * build time or refuses the build.
 *
 * Five entry points, deliberately. PLUG_API_ENTRY_POINTS below is asserted
 * against the struct by plugin/test/test_boundaries.py, so a sixth costs an
 * edit to a test's expected number: the integration surface can still grow,
 * but only by someone saying out loud in a diff that it is growing. That is
 * the difference between an architecture and an intention.
 *
 * There are no plugin names in this file, and none anywhere else in the core.
 * What is in an image is a table generated from the manifests by
 * plugin/plugc.py, and the same test fails if a plugin identifier ever appears
 * in hand-written core code.
 */
/* @req PLG-2 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define PLUG_API_ENTRY_POINTS 5

typedef struct {
    /* Once, at boot, after every capability the manifest asked for has been
     * linked in — which the composer guarantees, so this never has to check.
     * Anything but ESP_OK leaves the plugin out of the running set and says
     * so on the console, rather than half-starting it. */
    esp_err_t (*init)(void);

    /* The LumiLang document this plugin puts on screen, or NULL for a library
     * plugin that only publishes a capability.
     *
     * The core does not own the pointer and must never free it. What it may
     * assume about how long the pointer lives is the part that had to change
     * when a plugin stopped necessarily being compiled in: it is valid until
     * the next call into this same plugin, and no longer. Every caller in the
     * tree already obeys that without knowing it - the document goes straight
     * into lumilang_render() and is not kept - so this weakens a promise nothing
     * was relying on.
     *
     * It used to say the pointer was a compiled-in constant, "which is what
     * makes a view free at runtime". That is still true of a linked plugin and
     * is still the reason this returns a pointer rather than filling a buffer.
     * It is not true of a module. A module's document lives in its linear
     * memory, which the core does not own, cannot free, and must not hold:
     * WAMR relocates that memory when it grows, so an address inside it is
     * valid only until the next thing that allocates. So for a module the
     * pointer is to a copy the wasm capability took at the moment view() was
     * called, bounded by CAP_WASM_TEXT_MAX and owned by the open app. Free at
     * runtime for one kind of plugin, one bounded copy per call for the other,
     * and the same rule stated for both. */
    const char *(*view)(void);

    /* A LumiLang `emit` from this plugin's own view, carrying the verb the
     * document chose. Actions are a closed vocabulary (lumilang/SPEC.md §7), so
     * this is the only way a document reaches code. */
    void (*event)(const char *verb);

    /* Teardown, when the plugin's view is replaced. Present so a plugin that
     * holds a socket has somewhere to close it. */
    void (*stop)(void);

    /* Called on the UI task while this plugin owns the screen, once per LVGL
     * pass. Optional, and most plugins leave it NULL.
     *
     * It is here because the alternative was worse. LVGL is single-threaded
     * and a plugin that fetches something cannot render the answer from the
     * task it fetched on; without a point where the UI task calls back into
     * the plugin, every such plugin would have to reach for lv_timer_create()
     * and hold a widget pointer of its own - which is the private arrangement
     * with the renderer this contract exists to prevent. One entry point, or
     * a rendering back door in every plugin that talks to a network.
     *
     * Cheap by obligation: it runs in the draw loop, so a tick that blocks is
     * a panel that stops. Poll a flag, do not do work here. */
    void (*tick)(void);
} plug_api_t;

typedef enum { PLUG_APP, PLUG_LIBRARY } plug_kind_t;

/* One row of the generated table. id, version and title come from the
 * manifest rather than being typed a second time in C, because two sources of
 * truth for a version is how a fleet ends up unable to say what it is
 * running. */
typedef struct {
    const char       *id;
    const char       *version;
    const char       *title;
    /* A glyph for a home screen to draw beside the title, from the manifest's
     * `icon`. Empty for a plugin that does not name one, which a home screen
     * renders as a title on its own rather than as a gap.
     *
     * It is a string rather than an enum because the core must not hold a list
     * of known apps and their pictures - that is exactly the registry PLG-1
     * forbids. What ships is whatever the plugin asked for, and an LVGL
     * built-in symbol is simply the UTF-8 the manifest wrote down. */
    const char       *icon;
    /* The panel shape this app was drawn for: "rect", "round", or "any".
     *
     * Advisory, never a gate. A document laid out for a rectangle still runs
     * on a round panel - scaled into the inscribed square, with its targets
     * shrinking below the size floor, which is a knowing trade because the
     * alternative is a round panel with almost no plugins. What this field
     * buys is the ability to say so: a home screen can mark a plugin as drawn
     * for a different shape instead of presenting every plugin as equally at
     * home everywhere. See lumilang/TOUCH.md rules 12 and 13. */
    const char       *shape;
    plug_kind_t       kind;
    /* Whether this app is the set's home screen, in the sets that carry
     * one. From the manifest's `home` field, so choosing a home is
     * a statement in the plugin that is one, not a rule in the core about
     * which id wins. PLG-9 asked for the app at boot to be chosen rather than
     * sorted; this is the choice. */
    bool              home;
    const plug_api_t *api;
} plug_entry_t;

/* Defined by the generated plugin_set component. Libraries sort before apps,
 * so table order is a valid start order. */
extern const plug_entry_t g_plug_set[];
extern const size_t       g_plug_count;

/* Which set this image is. g_plug_set_id is the short hash that appears in the
 * app version string, so the OTA path panel/ already has can compare sets the
 * same way it compares versions. */
extern const char g_plug_set_id[];
extern const char g_plug_set_canon[];

/* Start every plugin in the set and report each one. */
void plug_start_all(void);

/* The first app plugin in the set, or NULL if the set is only libraries. */
const plug_entry_t *plug_first_app(void);

/* Hand the screen to the next app in the set, tearing down the one that had
 * it. Apps are opened and closed rather than all resident at once, so exactly
 * one owns the screen and the others are not merely hidden — the outgoing
 * app's stop() runs before the incoming one's view is asked for. */
const plug_entry_t *plug_next_app(void);

/* Route a LumiLang emit to the plugin whose view is on screen. */
void plug_dispatch(const char *verb);

/* ---------------------------------------------------------------- rendering
 *
 * The four entry points above are what the core calls on a plugin. What
 * follows is the other direction: an app that hands the screen to another one,
 * and an app that redraws its own view, are both plugins calling out to the
 * core - the same shape as a capability. cap_control.h reached this conclusion
 * first and the reasoning is written out there.
 */

/* How a view reaches the screen. The core owns the renderer - plug.c has never
 * heard of LumiLang and must not - so the application registers this once at boot
 * and plug.c calls it whenever the active app changes or asks to redraw.
 * `state_json` may be NULL, in which case bound properties fall back to the
 * document's declared defaults. */
typedef void (*plug_render_fn)(const plug_entry_t *app, const char *state_json);
void plug_set_render(plug_render_fn fn);

/* Hand the screen to a named app, tearing down the one that had it. Returns
 * NULL - and changes nothing - if no app in this set carries that id, which is
 * the honest answer for a home screen offering a plugin composed out of
 * the image it is running in.
 *
 * This is how PLG-9 gets answered without a plugin id appearing in core code:
 * the id travels in from whichever app offered it, having been read out of
 * g_plug_set, and the core matches it against that same table. */
const plug_entry_t *plug_open(const char *id);

/* --------------------------------------------------------------- navigation
 *
 * Back, as a thing the runtime does to itself. @req UI-3
 *
 * The system gestures are core (panel/main/panel_gesture.c) and they do not
 * send anybody a message: `home` calls plug_home(), `back` calls plug_back().
 * Nothing subscribes, so nothing can fail to subscribe, and an app that has
 * never heard of gestures gets correct behaviour without doing anything. That
 * is the difference between a guarantee and a convention.
 */

/* How deep the runtime remembers where you came from. A fixed array, no
 * allocation, and the same shape as every other bound in this tree. Eight is
 * more levels than a composed set has apps; a ninth open drops the oldest,
 * because a bounded history that refuses to move is worse than one that
 * forgets its beginning. */
#define PLUG_NAV_MAX 8

/* The verb the runtime delivers to the focused app before it acts on `back`.
 * Reserved: `sys.` belongs to the runtime everywhere, a plugin document may
 * not emit one, and plugin/test/test_boundaries.py fails a plugin that does. */
#define PLUG_VERB_BACK "sys.back"

typedef enum {
    PLUG_BACK_APP,       /* the focused app consumed it and changed something */
    PLUG_BACK_POPPED,    /* went back to where the current app was opened from */
    PLUG_BACK_HOME,      /* nothing to pop; went to the home screen */
    PLUG_BACK_NOWHERE,   /* already home with nothing behind it. Say so. */
} plug_back_t;

/* Go back one.
 *
 * The focused app is asked first, the way Android asks onBackPressed: it gets
 * PLUG_VERB_BACK through its existing event() entry point, and consumes it by
 * calling plug_back_consumed() from inside that call. An app with a half-finished entry to
 * clear, or a sub-page to go up from, is the case this exists for. An app that does nothing gets the
 * right default, which is why this needed no change to the contract and no
 * sixth entry point.
 *
 * `force` skips asking. It is how the caller implements the escape that makes
 * the guarantee real - a second back gesture in quick succession reaches the
 * runtime whatever the app said the first time - because an app that consumes
 * back in a loop must not be able to trap somebody in front of a wall panel. */
plug_back_t plug_back(bool force);

/* Consume the back the runtime is currently delivering. Ignored at any other
 * time, so a plugin cannot arm it in advance or hold it. */
void plug_back_consumed(void);

/* Whether the app on screen is the home app. */
bool plug_at_home(void);

/* The home app, and where closing an app returns to (PLG-9).
 *
 * Home is chosen rather than sorted: it is the app whose manifest declares
 * `"home": true`. A set with none - a single-app image, which is most of them
 * - falls back to the first app, so a set does not have to carry a home screen
 * in order to boot. */
const plug_entry_t *plug_home(void);

/* Redraw the active app with fresh state. This is the whole of the
 * runtime's dynamic-value story: LumiLang re-renders a document rather than
 * mutating widgets, so an app that wants a new number on screen supplies new
 * state and says so. */
void plug_refresh(const char *state_json);

/* Give the active app its tick, if it asked for one. Called by the application
 * from the UI loop; plugins do not call this. */
void plug_tick(void);
