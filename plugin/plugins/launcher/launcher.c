/*
 * The home screen: every app this board can open, and where closing one returns
 * (PLG-9: `"home": true` in the manifest, plug_home() finds it). It is the one
 * plugin that builds its view, because its subject is the composed set
 * (g_plug_set) plus what storage holds (PLG-49); no plugin name appears here.
 */
/* @req PLG-2 */
/* @req PLG-9 */
/* @req FMT-1 */
/* @req UI-1 */
/* @req UI-125 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"

#include "cap_plugins.h"
#include "plug.h"

/* Written straight into the parser (plug_doc_writef()), so no app count overruns a buffer. @req CAP-6 */

#define OPEN_PREFIX "open."

#define PLAIN_ID "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-"

/* "e7faa9d 24 Nov": the commit ending the version string and the date of that commit, which plugc stamps
 * into the descriptor (a build cache reuses __DATE__, so the compile date dates no image). The set id when unreadable. */
static void build_stamp(char *out, size_t n)
{
    const esp_app_desc_t *d = esp_app_get_description();
    const char *plus = d ? strchr(d->version, '+') : NULL;
    const char *commit = plus ? strrchr(plus, '.') : NULL;
    char mon[4] = "";
    int day = 0;
    if (commit && commit[1] && sscanf(d->date, "%3s %d", mon, &day) == 2) {
        snprintf(out, n, "%s %d %s", commit + 1, day, mon);
        return;
    }
    snprintf(out, n, "%s", g_plug_set_id);
}

/* Whether a running app in the set can take stored bytes (plug.h's store):
 * without one, a stored tile could only be refused. @req PLG-49 */
static bool can_open_stored(void)
{
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        if (p->kind == PLUG_APP && p->api->view && p->api->reload &&
            plug_state(p) == PLUG_RUNNING) {
            return true;
        }
    }
    return false;
}

/* A tile opens `id`, with `number` ("_0", or "") that one of an app's several. An icon is a glyph or an image's `mdi:` name. */
static void tile(plug_doc_writer_t *w, const char *id, const char *number, const char *icon, const char *title)
{
    /* min_width decides the count a line holds; a round panel's inscribed
     * square cannot take 12 mm plus a gap. A `button` lays out no children,
     * so the inner row's `h: fill` is what centres them vertically. */
    plug_doc_writef(w,
                  "{\"type\":\"button\",\"id\":\"open_%s%s\",\"width\":\"fill\","
                  "\"height\":\"7mm\",\"min-width\":\"12mm\",\"min-height\":\"7mm\","
                  "\"when\":{\"round\":{\"min-width\":\"7mm\"},"
                  "\"regular\":{\"min-width\":\"28mm\",\"height\":\"12mm\"}},"
                  "\"class\":\"tile\",\"on\":{\"tap\":{\"emit\":\"" OPEN_PREFIX "%s%s\"}},"
                  "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"height\":\"fill\","
                  "\"justify\":\"center\",\"align\":\"center\","
                  "\"gap\":\"1.5mm\",\"children\":[",
                  id, number, id, number);
    if (icon && icon[0]) {
        plug_doc_writef(w, strncmp(icon, "mdi:", 4) ? "{\"type\":\"label\",\"text\":\"%s\",\"class\":\"icon\"},"
                           : "{\"type\":\"image\",\"src\":\"%s\",\"tint\":\"accent\",\"width\":\"4mm\",\"height\":\"4mm\"},", icon);
    }
    plug_doc_writef(w,
                  "{\"type\":\"label\",\"text\":\"%s\","
                  "\"class\":\"name\"}]}]},", title);
}

/* The tiles of an app with several that lead somewhere now, a bit each. @req PLG-196 */
static unsigned tiles_open(const plug_entry_t *p)
{
    unsigned open = 0;
    for (int number = 0; p->tiles[number].title; number++) {
        if (!p->api->offers || p->api->offers(number)) open |= 1u << number;
    }
    return open;
}

/* The tiles of a running app; false when it has none. A stopped app is not offered: opening it would be refused. @req PLG-37 */
static bool app_tiles(plug_doc_writer_t *w, const plug_entry_t *p)
{
    if (p->kind != PLUG_APP || !p->api->view || p->home || plug_state(p) != PLUG_RUNNING) {
        return false;
    }
    if (!p->tiles) {
        tile(w, p->id, "", p->icon, p->title);
        return true;
    }
    unsigned open = tiles_open(p);
    for (char number[] = "_0"; open >> (number[1] - '0'); number[1]++) {
        const plug_tile_t *at = &p->tiles[number[1] - '0'];
        if (open >> (number[1] - '0') & 1) tile(w, p->id, number, at->icon, at->title);
    }
    return open;
}

/* What the drawn home screen offers: a hash of the stored ids, in their order, and of the tiles apps with several show.
 * @req PLG-49 @req PLG-196 */
static uint32_t s_drawn;

static size_t stored_apps(cap_plugins_entry_t stored[CAP_PLUGINS_MAX], uint32_t *offered)
{
    size_t held = can_open_stored() ? cap_plugins_installed(stored, CAP_PLUGINS_MAX) : 0;
    *offered = 2166136261u;
    for (size_t index = 0; index < held; index++)
        for (const char *at = stored[index].id;; at++) {
            *offered = (*offered ^ (uint8_t) *at) * 16777619u;   /* the NUL too: it ends an id */
            if (!*at) break;
        }
    for (size_t index = 0; index < g_plug_count; index++)
        if (g_plug_set[index].tiles) *offered = (*offered ^ tiles_open(&g_plug_set[index])) * 16777619u;
    return held;
}

static void build(plug_doc_writer_t *w)
{
    /* `%%`: this is a format string. A name too long is cut with an ellipsis, never
     * mid-word; `regular` (the 400x300 e-paper) gets larger tiles, two a line,
     * names wrapped whole. @req UI-97 */
    plug_doc_writef(w,
                  "{\"lumilang\":1,\"id\":\"launcher\","
                  "\"globals\":{\"g.batt.present\":0,\"g.batt.level\":0,\"g.batt.alert\":0},"
                  "\"classes\":{"
                  "\"title\":{\"font\":\"label\",\"color\":\"muted\"},"
                  "\"tile\":{\"background-color\":\"surface-1\",\"border-radius\":\"1.5mm\","
                  "\"color\":\"fg\",\"padding\":\"1mm\"},"
                  "\"icon\":{\"font\":\"body\",\"color\":\"accent\"},"
                  "\"name\":{\"font\":\"label\",\"max-lines\":2,\"color\":\"fg\",\"width\":\"fill\",\"text-align\":\"center\","
                  "\"when\":{\"regular\":{\"font\":\"body\"}}},"
                  "\"none\":{\"font\":\"body\",\"color\":\"muted\"},"
                  "\"cell\":{\"padding\":\"0.3mm\",\"border-width\":\"0.3mm\",\"border-color\":\"muted\","
                  "\"border-radius\":\"0.4mm\"},"
                  "\"mark\":{\"background-color\":\"muted\"},"
                  "\"low\":{\"background-color\":\"danger\"}},"
                  "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
                  "\"padding\":\"2mm\",\"justify\":\"center\",\"align\":\"center\","
                  "\"children\":[{\"type\":\"col\",\"id\":\"home_body\","
                  "\"width\":\"fill\",\"height\":\"fill\",\"gap\":\"2mm\","
                  "\"when\":{\"round\":{\"width\":\"70%%\",\"height\":\"70%%\"}},"
                  "\"children\":[");

    char stamp[32];
    build_stamp(stamp, sizeof(stamp));
    plug_doc_write(w,
                  "{\"type\":\"row\",\"id\":\"home_head\",\"width\":\"fill\",\"justify\":\"center\","
                  "\"align\":\"center\",\"gap\":\"2mm\",\"when\":{\"round\":{\"type\":\"col\",\"gap\":\"0.5mm\"}},\"children\":[");
    plug_doc_writef(w,
                  "{\"type\":\"label\",\"id\":\"home_title\",\"text\":\"%s\",\"class\":\"title\"},", stamp);
    plug_doc_write(w,
                  "{\"type\":\"row\",\"id\":\"home_batt\",\"align\":\"center\",\"gap\":\"1mm\","
                  "\"hidden\":\"{g.batt.present == 0}\",\"children\":["
                  "{\"type\":\"row\",\"align\":\"center\",\"gap\":0,\"children\":["
                  "{\"type\":\"box\",\"width\":\"5mm\",\"height\":\"2.6mm\",\"class\":\"cell\","
                  "\"when\":{\"round\":{\"width\":\"3.5mm\",\"height\":\"1.8mm\"}},"
                  "\"children\":[{\"type\":\"box\",\"height\":\"fill\",\"width\":\"{g.batt.level * 1%}\","
                  "\"class\":\"{g.batt.alert == 0 ? 'mark' : 'low'}\"}]},"
                  "{\"type\":\"box\",\"width\":\"0.5mm\",\"height\":\"1.2mm\",\"class\":\"mark\"}]},"
                  "{\"type\":\"row\",\"gap\":0,\"children\":[{\"type\":\"label\",\"id\":\"home_batt_level\",\"class\":\"title\","
                  "\"text-align\":\"end\",\"text\":{\"$\":\"g.batt.level\",\"min\":0,\"max\":100}},"
                  "{\"type\":\"label\",\"text\":\"%\",\"class\":\"title\"}]}]}]},");

    /* Wrapped and scrolling: the glass decides how many tiles a line holds (#59). */
    plug_doc_writef(w,
                  "{\"type\":\"row\",\"id\":\"home_apps\",\"width\":\"fill\","
                  "\"height\":\"fill\",\"wrap\":true,\"gap\":\"2mm\","
                  "\"scroll\":\"y\",\"align\":\"start\",\"children\":[");

    /* After the set, stored apps, titled by id and only when the id needs no escaping. @req PLG-49 */
    cap_plugins_entry_t stored[CAP_PLUGINS_MAX];
    size_t held = stored_apps(stored, &s_drawn);

    int shown = 0;
    for (size_t i = 0; i < g_plug_count; i++) {
        shown += app_tiles(w, &g_plug_set[i]);
    }
    for (size_t i = 0; i < held; i++) {
        const char *id = stored[i].id;
        if (!plug_find(id) && strspn(id, PLAIN_ID) == strlen(id)) {
            tile(w, id, "", NULL, id);
            shown++;
        }
    }

    if (!shown) {
        plug_doc_writef(w,
                      "{\"type\":\"label\",\"id\":\"home_empty\","
                      "\"text\":\"No apps in this set. Settings names the "
                      "image it is.\",\"width\":\"fill\",\"max-lines\":3,"
                      "\"class\":\"none\"},");
    }

    /* The flow, the body, the root, the document; the writer drops the last comma. */
    plug_doc_write(w, "]}]}]}}");
}

static const char *view(void)
{
    /* A view, not state: only a view's braces are expressions, and the battery row's hidden is one. @req UI-183 */
    plug_doc_writer_t *writer = plug_view_write_begin();
    build(writer);
    return plug_view_written(writer);
}

static void event(const char *verb)
{
    if (!verb || strncmp(verb, OPEN_PREFIX, strlen(OPEN_PREFIX))) {
        return;
    }
    const char *id = verb + strlen(OPEN_PREFIX);
    plug_open(id);
}

/* An app installed or removed by any path while home is up has its tile, or loses it, within two seconds. @req PLG-49 */
static void tick(void)
{
    plug_every(2000);
    cap_plugins_entry_t stored[CAP_PLUGINS_MAX];
    uint32_t offered;
    stored_apps(stored, &offered);
    if (offered != s_drawn) plug_refresh(NULL);
}

const plug_api_t launcher_api = {
    .view  = view,
    .event = event,
    .tick  = tick,
};
