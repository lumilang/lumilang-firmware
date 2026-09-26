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
 * composer generated, exactly as the core does, and out of the `plugins`
 * capability for what the board's storage holds beyond the set (PLG-49) - so
 * adding a plugin to a set, or pushing one to the board, adds a button here
 * and changes no file.
 */
/* @req PLG-2 */
/* @req PLG-9 */
/* @req FMT-1 */
/* @req UI-1 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"

#include "cap_plugins.h"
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
#define VIEW_MAX 4096

/* The most one tile can cost, and it is a bound rather than an estimate: 408
 * bytes of fixed JSON, plus two copies of an id, a title and an icon glyph.
 *
 * It has to be written down because the loop below stops on it, and the loop
 * has to stop on it because `snprintf(s_view + n, VIEW_MAX - n, ...)` returns
 * the length it *would* have written. One tile past the end and `n` exceeds
 * VIEW_MAX, `VIEW_MAX - n` goes negative, and the next call converts that to
 * a size_t of four billion. The old guard was 256 against a 242-byte tile,
 * which held by nine bytes and by nobody's intent; the tile is 335 bytes now
 * and the same guard would have been an overrun. This is the arithmetic that
 * has to be true, stated where the number it constrains is.
 *
 * The buffer doubled with it, so the capacity did not fall: 2048 held four
 * tiles of the old shape and would have held two of this one. It is still
 * bounded and it still says so when it truncates - a home screen that
 * silently drops the last app is a home screen that makes a plugin look like
 * it failed to compose - and #52's thirty apps will need a different answer
 * than a bigger buffer. */
#define TILE_MAX 512
static char s_view[VIEW_MAX];

/* Emitted verbs are "open.<id>". The prefix exists so the launcher can tell an
 * app button from any other action it might grow later without having to know
 * every id in advance - the same reason cap_control claims a prefix rather
 * than a verb. */
#define OPEN_PREFIX "open."

#define PLAIN_ID "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-"

/* What the first line of the first screen says.
 *
 * It used to be `g_plug_set_id` - `d95d80fb`, a hash, shown to a person
 * standing in front of a panel. The id is load-bearing and has not gone
 * anywhere: PLG-5 carries it in the version string, mkstore.py matches store
 * channels on it and panel_ota.c compares it once a minute, so nothing about
 * what this image *is* changes here. What changed is who the home screen is
 * addressed to. The id now has a row in the settings sheet, where somebody
 * diagnosing a panel looks; the home screen says when the image was built,
 * which is the thing a person can actually check against what they were told.
 *
 * `esp_app_desc_t` already carries it - `date` and `time` are `__DATE__` and
 * `__TIME__` from the build - so there is nothing to plumb and nothing new in
 * the image. It can be trusted because .github/workflows/build.yml keeps
 * `time_macros` *out* of ccache's sloppiness list on purpose: a cached object
 * may not carry another build's `__DATE__` when that object goes into an
 * image whose descriptor a panel in the field reports.
 *
 * Two things about the format. It is the *builder's* clock - UTC on a CI
 * runner, whatever the desk is set to otherwise - so it says "built" rather
 * than printing a bare time that a panel on a wall in Germany invites somebody
 * to read as local. And `__DATE__` is "Sep  2 2026", with a padding space and
 * a year nobody reads across a room, so it is reassembled as "2 Sep 14:32"
 * rather than printed raw.
 *
 * The set id is the fallback rather than a blank, because a descriptor this
 * cannot read is exactly when somebody needs to know which image this is.
 * Every byte written here comes from a month name, a digit or a colon, so it
 * needs no JSON escaping - unlike an SSID or a plugin title. */
static void build_stamp(char *out, size_t n)
{
    const esp_app_desc_t *d = esp_app_get_description();
    char mon[4] = "";
    int day = 0;
    if (d && sscanf(d->date, "%3s %d", mon, &day) == 2 && strlen(d->time) >= 5) {
        snprintf(out, n, "built %d %s %.5s", day, mon, d->time);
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

/* Entry `i` of what the home screen offers: the set's apps, then `stored`.
 * False when that entry gets no tile. */
static bool app_at(size_t i, const cap_plugins_entry_t *stored,
                   const char **id, const char **icon, const char **title)
{
    if (i >= g_plug_count) {
        *id = *title = stored[i - g_plug_count].id;
        *icon = NULL;
        return !plug_find(*id) && strspn(*id, PLAIN_ID) == strlen(*id);
    }
    const plug_entry_t *p = &g_plug_set[i];
    *id = p->id;
    *icon = p->icon;
    *title = p->title;
    /* Libraries have no view, and the home screen is not an app you launch
     * from the home screen. */
    /* plug_state(): an app the runtime has stopped is not offered.
     * Opening it would be refused and a tile that does nothing is
     * the least useful way to report anything, which is the
     * argument plug.c already makes about an app this set does not
     * carry. @req PLG-37 */
    return p->kind == PLUG_APP && p->api->view && !p->home &&
           plug_state(p) == PLUG_RUNNING;
}

static void build(void)
{
    int n = 0;
    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"lumilang\":1,\"id\":\"launcher\","
                  "\"classes\":{"
                  "\"title\":{\"font\":\"label\",\"color\":\"muted\"},"
                  /* `padding` is in the class and not on the tile, which is
                   * the whole of what a class is for. It was written out on
                   * every tile, and a tile per app meant a copy of it per
                   * app in the parsed document for as long as the home
                   * screen is up - for a property that is identical on all
                   * of them and always will be, because it is what the tile
                   * *is*. `lumilangcheck`'s style-duplication rule reports
                   * exactly this and is why it was noticed. */
                  "\"tile\":{\"background_color\":\"surface_1\",\"border_radius\":\"1.5mm\","
                  "\"color\":\"fg\",\"padding\":\"1mm\"},"
                  "\"icon\":{\"font\":\"body\",\"color\":\"accent\"},"
                  "\"name\":{\"font\":\"body\",\"color\":\"fg\"},"
                  "\"none\":{\"font\":\"body\",\"color\":\"muted\"}},"
                  /* The root centres one body, and the body is what knows
                   * the panel is round. On a circle the usable area is the
                   * inscribed square - 70% of the diameter, TOUCH.md rule 13
                   * - and that is a share of the glass rather than a distance
                   * across it, so it is written as one: a millimetre inset
                   * would be right at one density and wrong at the next, and
                   * the two round panels this project targets are the two
                   * densest it has. The same three lines are in ui_lock.c,
                   * ui_clock.c and ui_wifi.c, for the same reason. */
                  "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
                  "\"padding\":\"2mm\",\"justify\":\"center\",\"align\":\"center\","
                  "\"children\":[{\"type\":\"col\",\"id\":\"home_body\","
                  "\"width\":\"fill\",\"height\":\"fill\",\"gap\":\"2mm\","
                  /* `%%`, because this document is a format string: every
                   * one of these snprintf calls would otherwise read the `%`
                   * as a conversion and emit something that is not JSON. */
                  "\"when\":{\"round\":{\"width\":\"70%%\",\"height\":\"70%%\"}},"
                  "\"children\":[");

    char stamp[32];
    build_stamp(stamp, sizeof(stamp));
    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"type\":\"label\",\"id\":\"home_title\",\"text\":\"%s\","
                  "\"class\":\"title\"},", stamp);

    /* One wrapped, scrolling flow, and no statement anywhere about how many
     * tiles are on a line or where the last one ends.
     *
     * This was a plain column of full-width tiles, which is a layout that
     * works exactly as long as the space it was written against does not
     * change. Turning navigation to `buttons` takes a bar's height off the
     * bottom - 53 px on the 2.4" board - and the third tile of the shipped
     * three landed outside this container: drawn, off the glass, and
     * untappable at its own coordinates. Nothing scrolled, so the app that
     * installs other apps was gone, and `buttons` is the accessibility
     * default and the e-paper default. #59.
     *
     * The fix is the one the Samsung remote's three key pages were retired
     * for, and it is two properties rather than a number. `wrap` lets the
     * flow put as many tiles on a line as the glass holds - one on a 1.28"
     * round, three on an 800x480 - and `scroll` makes whatever still does
     * not fit reachable instead of absent, which is what a set of thirty
     * apps needs and what three apps on a short panel needs today.
     * SPEC.md section 6: a document declares its items and the container
     * fills the space it has. */
    n += snprintf(s_view + n, VIEW_MAX - n,
                  "{\"type\":\"row\",\"id\":\"home_apps\",\"width\":\"fill\","
                  "\"height\":\"fill\",\"wrap\":true,\"gap\":\"2mm\","
                  "\"scroll\":\"y\",\"align\":\"start\",\"children\":[");

    /* After the set, what storage holds that the set does not: plug_open()
     * opens those too. Titled by id (PLG-49's note), and skipped unless the id
     * is plain enough to splice into this document unescaped. @req PLG-49 */
    cap_plugins_entry_t stored[CAP_PLUGINS_MAX];
    size_t held = can_open_stored() ? cap_plugins_installed(stored, CAP_PLUGINS_MAX) : 0;

    int shown = 0;
    for (size_t i = 0; i < g_plug_count + held && n <= VIEW_MAX - TILE_MAX; i++) {
        const char *id, *icon, *title;
        if (!app_at(i, stored, &id, &icon, &title)) {
            continue;
        }
        /* A row inside the tile: glyph, then title. The icon is its own label
         * rather than being pasted into the title string, so a plugin that
         * names no icon renders a title at the same left edge as one that
         * does - a ragged list is what concatenation would give. */
        n += snprintf(s_view + n, VIEW_MAX - n,
                      /* Millimetres, converted by the panel's own density,
                       * for every measurement a finger meets. The tiles were
                       * once sized by their contents and came out 28 px on
                       * the bench - 4.3 mm, well under the floor in TOUCH.md
                       * rule 1 - which uicheck reported the first time it was
                       * pointed at a real screen instead of a fixture. A home
                       * screen is the one screen every person touches.
                       *
                       * `w: fill` and a millimetre floor under it are what
                       * make the wrap decide the count: the flow gives every
                       * tile an equal share of a line, and `min_width` is the
                       * width below which a name stops being readable, so the
                       * line takes as many as it can hold at that width and
                       * the rest start the next one. The document does not
                       * know, and must not know, whether that is one or four.
                       *
                       * The gaps were 6 and 10 device pixels - 1.0 mm and
                       * 1.7 mm on the bench, 0.3 mm and 0.6 mm on the 1.43"
                       * round. TOUCH.md rule 3 asks for 2 mm between two
                       * tappable edges and that is a distance, so it is
                       * written as one. */
                      "{\"type\":\"button\",\"id\":\"open_%s\",\"width\":\"fill\","
                      "\"height\":\"7mm\",\"min_width\":\"12mm\",\"min_height\":\"7mm\","
                      /* 12 mm is the width below which the name beside the
                       * icon stops being a name, so it is what decides how
                       * many tiles a line holds - not a count. A round panel
                       * gets 7 mm instead, and that is the one place a class
                       * patch is doing real work rather than tidying: the
                       * inscribed square of a 1.28" panel is 13 mm across, so
                       * a 12 mm floor and a 2 mm gap cannot both be honoured
                       * and LVGL resolves that by giving the tile no width at
                       * all. 7 mm is TOUCH.md rule 1's floor, which is the
                       * honest answer for a panel that holds one tile a line
                       * whatever we ask for. `round` sorts before the size
                       * classes and nothing here patches a size class, so it
                       * survives to the round panels that need it. */
                      "\"when\":{\"round\":{\"min_width\":\"7mm\"}},"
                      /* `h: fill` is what puts the label on the button's
                       * middle line, and it is load-bearing rather than
                       * tidy. `button` is the one container type lumilang.c
                       * builds with no flow at all - it is a container, so
                       * its children are built, but `lv_obj_set_flex_align`
                       * is never reached for it - so a button lays nothing
                       * out and a child of one lands at the top-left of the
                       * content box. A button that carries `text` escapes
                       * that because lumilang.c makes the label itself and
                       * calls `lv_obj_center` on it; every other button in
                       * this tree takes that path, and the tiles here are
                       * the only buttons in the project built from
                       * `children`, which is why they are the only ones
                       * that came out uncentred. With no flow on the parent
                       * neither axis is "main", so `h: fill` resolves as
                       * 100% of the button's content height rather than as
                       * flex-grow, the row becomes the full 32 px instead of
                       * the 20 px its text needs, and `align: center` -
                       * already here, and until now centring a row inside
                       * its own height - finally has slack to centre in.
                       * The label's centre was 6 px above the button's at
                       * 480x320 and 165 dpi before this - y 58 in a button
                       * whose centre is y 64. */
                      "\"class\":\"tile\",\"on\":{\"tap\":{\"emit\":\"" OPEN_PREFIX "%s\"}},"
                      "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"height\":\"fill\","
                      /* And `justify: center` for the other axis. The name
                       * used to be `w: fill`, which in a row is flex-grow -
                       * so the label box ran to the tile's right edge and
                       * the text sat flush against its left, while the tile
                       * itself was stretched to an equal share of the line.
                       * The surplus therefore all landed on the right, by an
                       * amount that depended on the length of the word.
                       * Measured on one row of three at 480x320 and 165 dpi:
                       * "Calculator" 8 px right of its button's centre,
                       * "Clock" 10 px left of its, "Plugins" 3 px left - an
                       * 18 px spread across three tiles that are all the
                       * same size. Text that is off-centre by a
                       * different distance in every button is what a person
                       * standing in front of the panel reads as "not
                       * centred", and it is why this is a distance rather
                       * than an alignment property - LumiLang has no text
                       * alignment to set. The name hugs its text now and the
                       * row centres it. */
                      "\"justify\":\"center\",\"align\":\"center\","
                      "\"gap\":\"1.5mm\",\"children\":[",
                      id, id);
        /* The glyph is emitted only when the plugin names one.
         *
         * It used to be an unconditional 3 mm box holding "" - deliberately,
         * because while the row was flush left a fixed slot was exactly what
         * made a plugin with no icon put its title at the same x as one with
         * an icon. That reasoning does not survive centring: an empty 3 mm
         * box and its 1.5 mm gap are 4.5 mm of content like any other, so a
         * centred group would have put the *name* 2.25 mm right of the
         * button's centre - on every plugin that names no icon, which is
         * most of them and all three in the set this was measured on. A
         * ragged left edge is not a thing a centred row has. */
        if (icon && icon[0]) {
            n += snprintf(s_view + n, VIEW_MAX - n,
                          "{\"type\":\"label\",\"text\":\"%s\","
                          "\"class\":\"icon\"},", icon);
        }
        n += snprintf(s_view + n, VIEW_MAX - n,
                      "{\"type\":\"label\",\"text\":\"%s\","
                      "\"class\":\"name\"}]}]},", title);
        shown++;
    }

    /* A set whose only app is the launcher is a legitimate thing to compose,
     * and it must say so rather than showing an empty box that looks broken. */
    if (!shown) {
        n += snprintf(s_view + n, VIEW_MAX - n,
                      "{\"type\":\"label\",\"id\":\"home_empty\","
                      "\"text\":\"No apps in this set. Settings names the "
                      "image it is.\",\"width\":\"fill\",\"max_lines\":3,"
                      "\"class\":\"none\"},");
    }

    /* Trim the trailing comma rather than tracking whether each child is the
     * last one: one place to get it wrong instead of three. */
    if (n > 0 && s_view[n - 1] == ',') {
        n--;
    }
    /* Closing the flow, then the body, then the root column, then the
     * document. */
    snprintf(s_view + n, VIEW_MAX - n, "]}]}]}}");

    if (n > VIEW_MAX - TILE_MAX) {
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
