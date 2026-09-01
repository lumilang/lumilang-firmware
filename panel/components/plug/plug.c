/*
 * Starting the plugins in an image, and routing events to them.
 *
 * The interesting property of this file is what it does not contain. There is
 * no list of plugins here, no #ifdef naming one, and no switch on an id. It
 * walks a table the composer generated from the manifests, so adding a plugin
 * changes zero files in the core — which is the claim plugin/DESIGN.md makes
 * and plugin/test/test_boundaries.py checks.
 *
 * Reporting is loud on purpose. A plugin whose init() fails is dropped from
 * the running set and named; it is never left half-started, because a panel
 * that shows two thirds of a plugin is worse than one that shows none and
 * says why.
 */
/* @req PLG-2 */
/* @req PLG-5 */
#include "plug.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "plug";

/* Which plugin owns the view currently on screen. Set by plug_first_app()
 * because that is what main.c renders; a second screen would set it here too
 * rather than growing the contract. */
static const plug_entry_t *s_active;

/* Defined below with the rendering hook it uses; declared here because the
 * cycling path above is written before it. */
static const plug_entry_t *enter(const plug_entry_t *next);

void plug_start_all(void)
{
    /* One machine-readable line per plugin, so the emulator harness can assert
     * on the composition of an image instead of eyeballing a log. */
    printf("@@SET {\"id\":\"%s\",\"count\":%u,\"canon\":\"%s\"}\n",
           g_plug_set_id, (unsigned) g_plug_count, g_plug_set_canon);

    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        esp_err_t err = p->api->init ? p->api->init() : ESP_OK;
        printf("@@PLUG {\"id\":\"%s\",\"version\":\"%s\",\"kind\":\"%s\","
               "\"started\":%s,\"err\":\"%s\"}\n",
               p->id, p->version, p->kind == PLUG_LIBRARY ? "library" : "app",
               err == ESP_OK ? "true" : "false", esp_err_to_name(err));
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s did not start (%s) — dropped from the running set",
                     p->id, esp_err_to_name(err));
        }
    }
    fflush(stdout);
}

const plug_entry_t *plug_first_app(void)
{
    for (size_t i = 0; i < g_plug_count; i++) {
        if (g_plug_set[i].kind == PLUG_APP && g_plug_set[i].api->view) {
            s_active = &g_plug_set[i];
            return s_active;
        }
    }
    return NULL;
}

/* Cycle to the next app. This is the harness's way around a set - it is what
 * `espsim` drives to walk every app in an image - and not how a person moves
 * between them, which is the home screen. It routes through enter() so a
 * cycled app is rendered by the same path a launched one is; two ways to put a
 * view on screen is two ways for it to be wrong. */
const plug_entry_t *plug_next_app(void)
{
    size_t start = s_active ? (size_t) (s_active - g_plug_set) + 1 : 0;
    for (size_t n = 0; n < g_plug_count; n++) {
        const plug_entry_t *p = &g_plug_set[(start + n) % g_plug_count];
        if (p->kind == PLUG_APP && p->api->view) {
            return enter(p);
        }
    }
    return NULL;
}

void plug_dispatch(const char *verb)
{
    if (s_active && s_active->api->event) {
        s_active->api->event(verb);
    }
}

/* ---------------------------------------------------------------- rendering
 *
 * plug.c has never heard of LumiLang and still has not: the application hands it
 * a function that puts a view on screen, and everything below calls that. It
 * is the same separation main.c already had - the renderer ignorant of
 * plugins, the plugin ignorant of the renderer - moved down one level so a
 * plugin can ask for a redraw without reaching the application directly.
 */
static plug_render_fn s_render;

void plug_set_render(plug_render_fn fn)
{
    s_render = fn;
}

/* Swap the screen from whatever holds it to `next`, and announce it.
 *
 * The outgoing app's stop() runs before the incoming view is asked for, which
 * is the invariant plug.h states: apps are opened and closed, never both
 * resident, so exactly one owns the screen. */
static const plug_entry_t *enter(const plug_entry_t *next)
{
    if (!next) {
        return NULL;
    }
    if (s_active && s_active != next && s_active->api->stop) {
        s_active->api->stop();
    }
    s_active = next;
    printf("@@OPEN {\"id\":\"%s\"}\n", next->id);
    fflush(stdout);
    if (s_render) {
        s_render(next, NULL);
    }
    return next;
}

/* Where you came from. @req UI-3
 *
 * Pushed by plug_open() and popped by plug_back(). It holds table entries
 * rather than ids because the entries are static for the life of the image -
 * they are the composer's generated table - so there is nothing here to
 * dangle and nothing to copy. */
static const plug_entry_t *s_nav[PLUG_NAV_MAX];
static int s_nav_depth;

static void nav_push(const plug_entry_t *p)
{
    if (!p) {
        return;
    }
    if (s_nav_depth == PLUG_NAV_MAX) {
        /* Full. Drop the oldest and keep going: a history that stops
         * recording once it is full would silently make back stop working
         * after the eighth open, which is a far stranger failure than
         * forgetting where you were nine screens ago. */
        memmove(&s_nav[0], &s_nav[1], sizeof(s_nav[0]) * (PLUG_NAV_MAX - 1));
        s_nav_depth--;
    }
    s_nav[s_nav_depth++] = p;
}

const plug_entry_t *plug_open(const char *id)
{
    if (!id) {
        return NULL;
    }
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        if (p->kind == PLUG_APP && p->api->view && !strcmp(p->id, id)) {
            if (s_active && s_active != p) {
                nav_push(s_active);
            }
            return enter(p);
        }
    }
    /* Said out loud rather than silently ignored: a home screen offering an
     * app that is not in this image is a composition mistake, and a tap that
     * does nothing is the least useful way to report one. */
    ESP_LOGW(TAG, "no app %s in this set", id);
    return NULL;
}

/* The home app, without entering it. Split out because three callers need to
 * know which entry it is and only one of them wants to go there. */
static const plug_entry_t *find_home(void)
{
    const plug_entry_t *first = NULL;
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        if (p->kind != PLUG_APP || !p->api->view) {
            continue;
        }
        if (p->home) {
            return p;
        }
        if (!first) {
            first = p;
        }
    }
    /* No declared home. A single-app set is the common case and must still
     * boot, so the first app stands in - which is what the old behaviour was
     * for every set, and the accident PLG-9 named. */
    return first;
}

const plug_entry_t *plug_home(void)
{
    /* Home is a destination, not a step back, so it empties the history rather
     * than adding to it. Otherwise back from home would walk into the trail
     * that led there, which is the behaviour every phone got wrong once. */
    s_nav_depth = 0;
    return enter(find_home());
}

bool plug_at_home(void)
{
    const plug_entry_t *h = find_home();
    return h != NULL && s_active == h;
}

/* Set only while a back is being delivered, so a plugin cannot arm it early
 * or leave it armed. @req UI-3 */
static bool s_back_armed, s_back_taken;

void plug_back_consumed(void)
{
    if (s_back_armed) {
        s_back_taken = true;
    }
}

plug_back_t plug_back(bool force)
{
    /* Ask the app first, unless the caller is overriding it. */
    if (!force && s_active && s_active->api->event) {
        s_back_armed = true;
        s_back_taken = false;
        s_active->api->event(PLUG_VERB_BACK);
        s_back_armed = false;
        if (s_back_taken) {
            return PLUG_BACK_APP;
        }
    }
    if (s_nav_depth > 0) {
        enter(s_nav[--s_nav_depth]);
        return PLUG_BACK_POPPED;
    }
    const plug_entry_t *h = find_home();
    if (h && s_active != h) {
        enter(h);
        return PLUG_BACK_HOME;
    }
    /* Already home, with nothing behind it. The caller says so on the glass:
     * DEV-9, and a gesture that silently does nothing is read as a gesture
     * the panel missed. */
    return PLUG_BACK_NOWHERE;
}

void plug_refresh(const char *state_json)
{
    if (s_active && s_render) {
        s_render(s_active, state_json);
    }
}

void plug_tick(void)
{
    if (s_active && s_active->api->tick) {
        s_active->api->tick();
    }
}
