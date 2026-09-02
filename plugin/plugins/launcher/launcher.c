/*
 * The home screen.
 *
 * PLG-9 asked two questions and this answers both. "The app shown at boot is
 * chosen, not sorted": this plugin declares `"home": true` in its manifest, the
 * composer puts that in the generated table, and plug_home() looks for it -
 * so the choice is a statement made by the plugin that is the home, not a rule
 * in the core about which id wins, and a set without a launcher still boots by
 * falling back to its first app. "Closing an app returns to a defined screen":
 * this is that screen, and plug_home() is how anything gets back to it.
 *
 * Why this one builds its view instead of embedding it
 * ----------------------------------------------------
 * Every other plugin ships its document as a compiled-in constant, which is
 * what makes a view cost nothing at runtime. The launcher cannot: what it has
 * to draw is the list of apps in the set it was composed into, and that is not
 * known when the plugin is written - only when plugc has resolved the set. So
 * it walks g_plug_set and emits a document into a static buffer.
 *
 * That is not a licence for plugins generally to generate their views. It is
 * specifically the plugin whose subject *is* the set, and there is exactly one
 * of those. A plugin that generates a view it could have written down has
 * given up the thing that makes LumiLang checkable - lumilang/lumilangcheck.py can
 * validate a file in CI and cannot validate a string that does not exist until
 * a board boots.
 *
 * There is still no plugin name in here. It reads ids out of the table the
 * composer generated, exactly as the core does, which is why adding a plugin
 * to a set adds a button here and changes no file.
 */
/* @req PLG-2 */
/* @req PLG-9 */
/* @req FMT-1 */
/* @req UI-1 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"

#include "plug.h"

static const char *TAG = "launcher";

/* One document, rebuilt whenever the home screen is opened.
 *
 * Sized for the sets this project composes rather than for an arbitrary one:
 * a bench target has a megabyte and a half of app slot and a set that filled
 * this buffer would have run out of flash long before it ran out of buttons.
 * It is still bounded and still says so when it truncates, because a home
 * screen that silently drops the last app is a home screen that makes a
 * plugin look like it failed to compose. */
#define VIEW_MAX 2048
static char s_view[VIEW_MAX];

/* Emitted verbs are "open.<id>". The prefix exists so the launcher can tell an
 * app button from any other action it might grow later without having to know
 * every id in advance - the same reason cap_control claims a prefix rather
 * than a verb. */
#define OPEN_PREFIX "open."

static void build(void)
{
    int n = 0;
    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"lumilang\":1,\"id\":\"launcher\","
                  "\"styles\":{"
                  "\"title\":{\"font\":\"sm\",\"color\":\"muted\"},"
                  "\"tile\":{\"bg\":\"surface\",\"radius\":6,\"pad\":6},"
                  "\"icon\":{\"font\":\"md\",\"color\":\"accent\"},"
                  "\"name\":{\"font\":\"md\",\"color\":\"fg\"},"
                  "\"none\":{\"font\":\"md\",\"color\":\"muted\"}},"
                  "\"root\":{\"t\":\"col\",\"w\":\"fill\",\"h\":\"fill\","
                  "\"pad\":8,\"gap\":6,\"children\":[");

    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"t\":\"label\",\"id\":\"home_title\",\"text\":\"%s\","
                  "\"s\":\"title\"},", g_plug_set_id);

    int shown = 0;
    for (size_t i = 0; i < g_plug_count && n < VIEW_MAX - 256; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        /* Libraries have no view, and the home screen is not an app you launch
         * from the home screen. */
        if (p->kind != PLUG_APP || !p->api->view || p->home) {
            continue;
        }
        /* A row inside the tile: glyph, then title. The icon is its own label
         * rather than being pasted into the title string, so a plugin that
         * names no icon renders a title at the same left edge as one that
         * does - a ragged list is what concatenation would give. */
        n += snprintf(s_view + n, VIEW_MAX - n,
                      /* 7 mm, converted by the panel's own density. The
                       * tiles were sized by their contents and came out 28 px
                       * on the bench - 4.3 mm, well under the floor in
                       * TOUCH.md rule 1 - which uicheck reported the first
                       * time it was pointed at a real screen instead of a
                       * fixture. A home screen is the one screen every person
                       * touches. */
                      "{\"t\":\"button\",\"id\":\"open_%s\",\"w\":\"fill\","
                      "\"h\":\"7mm\","
                      "\"s\":\"tile\",\"on\":{\"tap\":{\"emit\":\"" OPEN_PREFIX "%s\"}},"
                      "\"children\":[{\"t\":\"row\",\"w\":\"fill\","
                      "\"align\":\"center\",\"gap\":10,\"children\":["
                      "{\"t\":\"label\",\"text\":\"%s\",\"w\":18,\"s\":\"icon\"},"
                      "{\"t\":\"label\",\"text\":\"%s\",\"s\":\"name\"}]}]},",
                      p->id, p->id, p->icon ? p->icon : "", p->title);
        shown++;
    }

    /* A set whose only app is the launcher is a legitimate thing to compose,
     * and it must say so rather than showing an empty box that looks broken. */
    if (!shown) {
        n += snprintf(s_view + n, VIEW_MAX - n,
                      "{\"t\":\"label\",\"id\":\"home_empty\","
                      "\"text\":\"no apps in this set\",\"s\":\"none\"},");
    }

    /* Trim the trailing comma rather than tracking whether each child is the
     * last one: one place to get it wrong instead of three. */
    if (n > 0 && s_view[n - 1] == ',') {
        n--;
    }
    snprintf(s_view + n, VIEW_MAX - n, "]}}");

    if (n >= VIEW_MAX - 256) {
        ESP_LOGW(TAG, "the set has more apps than the home screen can draw - "
                      "the list is truncated, not the image");
    }
}

static const char *view(void)
{
    build();
    return s_view;
}

static void event(const char *verb)
{
    if (!verb || strncmp(verb, OPEN_PREFIX, strlen(OPEN_PREFIX))) {
        return;
    }
    const char *id = verb + strlen(OPEN_PREFIX);
    /* plug_open() reports a miss itself, and changes nothing when it misses -
     * so a button for an app that is not in this image leaves the launcher on
     * screen rather than blanking it. */
    plug_open(id);
}

const plug_api_t launcher_api = {
    .view  = view,
    .event = event,
};
