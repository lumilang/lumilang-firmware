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

#include "cap_plugins.h"
#include "plug.h"

/* Written straight into the parser (plug_doc_writef()), so no app count overruns a buffer. @req CAP-6 */

#define OPEN_PREFIX "open."

#define PLAIN_ID "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-"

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

/* ---- what the home screen offers, with no word of how it looks ---- */

typedef struct {
    const char *id, *icon, *title, *line;
    char number[3];      /* "_1": that one of an app's several tiles; "" the first */
    plug_link_t link;    /* a way in's; an app's is PLUG_LINK_NONE */
} entry_t;

__attribute__((weak)) const char *plug_language(void);

static bool german(void)
{
    const char *tag = plug_language ? plug_language() : NULL;
    return tag && !strncmp(tag, "de", 2);
}

static const char *in_language(const char *english, const char *in_german) { return in_german && german() ? in_german : english; }

typedef void (*entry_fn)(void *context, const entry_t *entry);

/* An app's own tiles that lead somewhere now; how many. @req PLG-196 */
static int own_tiles(const plug_entry_t *p, entry_fn each, void *context)
{
    int count = 0;
    for (const plug_tile_t *at = p->tiles; at && at->title; at++) {
        const int tile = (int) (at - p->tiles);
        if (p->api->offers && !p->api->offers(tile)) continue;
        entry_t entry = { .id = p->id, .icon = at->icon, .title = at->title, .line = in_language(at->line, at->line_de),
                          .link = p->api->link ? p->api->link(tile) : PLUG_LINK_NONE };
        if (tile) entry.number[0] = '_', entry.number[1] = (char) ('0' + tile);   /* the schema allows eight */
        each(context, &entry), count++;
    }
    return count;
}

/* A stopped app is not offered: opening it would be refused. @req PLG-37 */
static bool openable(const plug_entry_t *p) { return p->kind == PLUG_APP && p->api->view && !p->home && plug_state(p) == PLUG_RUNNING; }

/* A stored app has only its id for a name: `sonos-app` reads Sonos, `scarf-hare` Scarf hare. @req PLG-49 */
static const char *spoken(const char *id, char name[CAP_PLUGINS_ID_LEN])
{
    size_t length = strlen(id);
    if (length > 4 && !strcmp(id + length - 4, "-app")) length -= 4;
    for (size_t at = 0; at < length; at++) name[at] = id[at] == '-' || id[at] == '_' ? ' ' : id[at];
    name[length] = '\0';
    if (name[0] >= 'a' && name[0] <= 'z') name[0] -= 'a' - 'A';
    return name;
}

/* Every way in (an app with tiles of its own), or every other app, then the stored ones; how many. @req PLG-49 */
/* @cost O(apps) per call; apps <= the set's and CAP_PLUGINS_MAX stored */
static int offered(bool ways, const cap_plugins_entry_t *stored, size_t held, entry_fn each, void *context)
{
    int count = 0;
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        if (!openable(p) || ways != (p->tiles != NULL)) continue;
        const entry_t entry = { .id = p->id, .icon = p->icon, .title = in_language(p->title, p->title_de) };
        if (ways) count += own_tiles(p, each, context);
        else each(context, &entry), count++;
    }
    for (size_t i = 0; !ways && i < held; i++) {
        char name[CAP_PLUGINS_ID_LEN];
        const entry_t entry = { .id = stored[i].id, .title = spoken(stored[i].id, name) };
        if (plug_find(entry.id) || strspn(entry.id, PLAIN_ID) != strlen(entry.id)) continue;
        each(context, &entry), count++;
    }
    return count;
}

/* What the drawn home screen offers from storage: a hash of the stored ids, in their order. @req PLG-49 */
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
    return held;
}

__attribute__((weak)) void plug_screen(plug_screen_t *screen);   /* plug.h */

/* A hash of every connection a way in tells of, and the glass's shape: the document is written for both. */
static uint32_t told(void)
{
    plug_screen_t screen = { 0 };
    if (plug_screen) plug_screen(&screen);
    uint32_t hash = ((uint32_t) screen.width << 16 | (uint32_t) (screen.height << 2) | (uint32_t) screen.battery << 1 | german()) * 16777619u ^ (uint32_t) screen.covered;
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        for (const plug_tile_t *at = p->tiles; at && at->title; at++) {
            const int tile = (int) (at - p->tiles);
            hash = (hash ^ (uint32_t) (p->api->offers && !p->api->offers(tile) ? 9 : p->api->link ? p->api->link(tile) : 0)) * 16777619u;
        }
    }
    return hash;
}
static uint32_t s_told;

/* ---- the look: Horizon ---- */

__attribute__((weak)) bool plug_inks_only(void);                 /* plug.h */
#define HILL_PIECES "M0 450L1 428L2 413L3 404L4 399L5 398L6 399L7 404L8 413L9 428L10 450Z"
#define EDGE_PIECES "M0 180L1 117L2 76L3 50L4 35L5 30L6 35L7 50L8 76L9 117L10 180L9 122L8 84L7 60L6 46L5 42L4 46L3 60L2 84L1 122Z"

/* Where the parts stand, in tenths of a hundredth of the glass's height; `sky`: the scene's height against the usual, in hundredths. */
typedef struct { int16_t sky, clock, battery, heading, cards, cards_height, apps, apps_height; } places_t;
enum { USUAL, SCROLLED, LOW, LOW_SCROLLED, ROUND, ROUND_SCROLLED, ROUND_PILL, ROUND_PILL_SCROLLED };
static const places_t PLACES[] = {
    [USUAL]               = {100, 160, 280, 470, 650, 250, 890, 190},
    [SCROLLED]            = {100, 160, 280, 470, 620, 210, 865, 270},   /* a small one: the scroll bar's lane wants room */
    [LOW]                 = { 74, 115, 215, 373, 565, 250, 850, 260},   /* under 32 mm, the navigation bar below it */
    [LOW_SCROLLED]        = { 74, 115, 215, 373, 555, 230, 845, 330},
    [ROUND]               = {100, 170, 260, 440, 610, 230, 830, 200},
    [ROUND_SCROLLED]      = {100, 170, 260, 440, 610, 230, 895, 330},   /* the lane falls below the glass */
    [ROUND_PILL]          = { 74, 125,   0, 335, 480, 200, 685, 200},   /* all of it above the home key */
    [ROUND_PILL_SCROLLED] = { 74, 125,   0, 335, 480, 200, 823, 475},   /* and the lane below the glass */
};

/* The type each part is set in. */
typedef struct { const char *clock, *name, *line, *battery, *letter; } type_t;
static const type_t NARROW = {"title", "label", "caption", "caption", "title"}, SMALL = {"title", "body", "caption", "caption", "body"},
                    DENSE = {"title", "title", "caption", "caption", "title"},   /* a small round glass of many pixels: small letters would be hair-thin */
                    LARGE = {"numeral", "title", "label", "label", "title"}, WALL = {"numeral", "title", "body", "label", "title"};

/* The board the document is written for: it carries only what this one shows. */
typedef struct {
    plug_doc_writer_t *w;
    plug_screen_t screen;
    const places_t *places;
    const type_t *type;
    bool small, coarse, round, portrait, inks;   /* coarse: curves in few pieces */
    bool dense, pill, more;      /* pill: the home key lies over a round glass; more: apps beyond one line */
    int short_mm, icon;          /* icon: tenths of a millimetre */
    int card;                    /* a card's height, tenths of a millimetre */
    bool named;                  /* the apps show their names */
    int ways, apps, across, line;   /* across: the apps one line holds; line: its width in hundredths of the glass */
    size_t longest;              /* the longest app name's bytes */
    bool letters;                /* an app names no picture */
    entry_t way;                 /* the last way in, whose connection the heading tells */
} look_t;

static bool pictured(const entry_t *entry) { return entry->icon && !strncmp(entry->icon, "mdi:", 4); }

static void measure(void *context, const entry_t *entry)
{
    look_t *look = context;
    if (entry->line || entry->link) look->way = *entry;
    else if (strlen(entry->title) > look->longest) look->longest = strlen(entry->title);
    if (!pictured(entry)) look->letters = true;
}

static void icon(const look_t *look, const entry_t *entry, const char *ink)
{
    if (pictured(entry))
        plug_doc_writef(look->w, "{\"type\":\"image\",\"src\":\"%s\",\"tint\":\"%s\",\"class\":\"icon\"},", entry->icon, ink);
    else   /* an app that names none: a glyph, or its first letter, in a picture's box: the names below stand on one line */
        plug_doc_writef(look->w, "{\"type\":\"col\",\"class\":\"icon\",\"align\":\"center\",\"justify\":\"center\",\"children\":[{\"type\":\"label\",\"text\":\"%.*s\",\"class\":\"letter\"}]},", entry->icon && entry->icon[0] ? 4 : 1,
                        entry->icon && entry->icon[0] ? entry->icon : entry->title);
}

static void opens(const look_t *look, const entry_t *entry, const char *class)
{
    plug_doc_writef(look->w, "{\"type\":\"col\",\"id\":\"open_%s%s\",\"on\":{\"tap\":{\"emit\":\"" OPEN_PREFIX "%s%s\"}},\"class\":\"%s\",\"children\":[",
                    entry->id, entry->number, entry->id, entry->number, class);
}

static const char *link_ink(plug_link_t link) { return link == PLUG_LINK_LOST ? "danger" : "accent"; }

static void way(void *context, const entry_t *entry)
{
    const look_t *look = context;
    opens(look, entry, "card");
    const bool told = entry->link != PLUG_LINK_NONE;   /* the heading says more than the line would */
    const bool line = entry->line && !told && !look->round && !look->portrait;
    if (!look->round && look->card >= (line ? 115 : look->portrait ? 95 : 80)) icon(look, entry, link_ink(entry->link));
    plug_doc_writef(look->w, "{\"type\":\"label\",\"text\":\"%s\",\"class\":\"name\"},", entry->title);
    if (line) plug_doc_writef(look->w, "{\"type\":\"label\",\"text\":\"%s\",\"class\":\"line\"},", entry->line);
    plug_doc_write(look->w, "]},");
}

static void app(void *context, const entry_t *entry)
{
    const look_t *look = context;
    opens(look, entry, "app");
    icon(look, entry, "accent");
    if (look->named) plug_doc_writef(look->w, "{\"type\":\"label\",\"text\":\"%s\",\"class\":\"line\"},", entry->title);
    plug_doc_write(look->w, "]},");
}

static void type_classes(const look_t *look)
{
    plug_doc_writer_t *w = look->w;
    const type_t *type = look->type;
    plug_doc_writef(w, "\"clock\":{\"font\":\"%s\"},", type->clock);
    if (look->way.link) plug_doc_writef(w, "\"told\":{\"color\":\"%s\"},", link_ink(look->way.link));
    plug_doc_writef(w, "\"name\":{\"font\":\"%s\",\"text-align\":\"center\",\"width\":\"fill\"%s},", type->name,
                    look->round || look->portrait ? ",\"max-lines\":2" : "");
    plug_doc_writef(w, "\"line\":{\"font\":\"%s\",\"color\":\"muted\",\"text-align\":\"center\",\"width\":\"fill\"%s},", type->line,
                    look->longest > 10 ? ",\"max-lines\":1,\"text-overflow\":\"ellipsis\"" : "");   /* only a name that may not fit pays for it */
    if (look->letters) plug_doc_writef(w, "\"letter\":{\"font\":\"%s\",\"color\":\"accent\"},", type->letter);
    if (look->screen.battery)
        plug_doc_writef(w, "\"batt\":{\"font\":\"%s\",\"color\":\"muted\"},\"low\":{\"font\":\"%s\",\"color\":\"danger\"},", type->battery, type->battery);
}

static void classes(const look_t *look)
{
    plug_doc_writer_t *w = look->w;
    plug_doc_write(w, "{\"lumilang\":1,\"id\":\"launcher\",\"globals\":{\"g.time.hour\":0,\"g.time.minute\":0,\"g.time.valid\":0");
    if (look->screen.battery) plug_doc_write(w, ",\"g.batt.present\":0,\"g.batt.level\":0,\"g.batt.alert\":0");
    plug_doc_write(w, "},\"classes\":{\"star\":{\"background-color\":\"muted\",\"border-radius\":512,\"opacity\":80},"
                      "\"faint\":{\"background-color\":\"muted\",\"border-radius\":512,\"opacity\":40},"
                      "\"glow\":{\"background-color\":\"accent\",\"fill-glow\":100,\"opacity\":70},"
                      "\"sun\":{\"background-color\":\"accent\",\"border-radius\":512},"
                      "\"near\":{\"fill-color\":\"bg\"},\"lit\":{\"fill-color\":\"accent\"},");
    if (!look->inks)
        plug_doc_writef(w, "\"ground\":{\"background-color\":\"accent-container\",\"gradient-to\":\"bg\",\"gradient-shape\":\"radial\",\"fill-grain\":2,"
                           "\"width\":%d,\"height\":%d},", look->screen.width, look->screen.height * look->places->sky / 100);
    type_classes(look);
    plug_doc_writef(w, "\"icon\":{\"width\":\"%d.%dmm\",\"height\":\"%d.%dmm\"},", look->icon / 10, look->icon % 10, look->icon / 10, look->icon % 10);
    const char *gap = look->short_mm < 60 ? "0.1mm" : "1mm";
    const plug_link_t link = look->way.link;
    const int dot = look->screen.dpi / 100 + 1;   /* the gap between two apps, rounded up */
    char width[16] = "\"fill\"";
    if (look->across < look->apps) snprintf(width, sizeof width, "%d", look->screen.width * look->line * 2 / (100 * (2 * look->across + !look->round)) - (look->round ? dot : 0));
    plug_doc_writef(w, "\"app\":{\"width\":%s,\"height\":\"fill\",\"align\":\"center\",\"justify\":\"%s\",\"gap\":\"%s\"%s},", width,
                    look->round ? "start" : "center", gap, look->round ? ",\"padding\":\"0.2mm\"" : "");
    plug_doc_writef(w, "\"card\":{\"width\":\"fill\",\"height\":\"fill\",\"align\":\"center\",\"justify\":\"center\",\"gap\":\"%s\",\"padding\":\"0.5mm\","
                       "\"background-color\":\"surface-1\",\"border-width\":%d,\"border-color\":\"%s\",\"border-radius\":\"%dmm\"}},",
                    gap, link ? 2 : 1, link ? link_ink(link) : "outline", look->small ? 2 : 3);
}

/* The sky over the edge of a planet: a glow, 26 stars, the lit edge and its sun; 45 % of the glass, 41 % of a round one, where the group
 * stands higher. Nothing here moves. */
static void sky(const look_t *look)
{
    plug_doc_writer_t *w = look->w;
    const int height = look->screen.height, lesser = look->screen.width < height ? look->screen.width : height;
    if (!look->inks) {   /* drawn only where it shows: as high as the sky, its top edge on row 0 */
        const int half = height * look->places->sky / 100 * (look->round ? 205 : 225) / 1000, at = (half * 10000 + height - 1) / height;
        plug_doc_writef(w, "{\"type\":\"col\",\"at\":[50,%d.%02d],\"width\":%d,\"height\":%d,\"children\":[{\"type\":\"box\",\"class\":\"ground\"}]},",
                        at / 100, at % 100, look->screen.width, 2 * half);
    }
    const int middle = look->places->sky * (look->round ? 185 : 225) / 10, tall = look->places->sky * 45;
    plug_doc_writef(w, "{\"type\":\"shapes\",\"at\":[50,%d.%02d],\"width\":\"100%%\",\"height\":\"%d.%02d%%\",\"children\":["
                       "{\"type\":\"repeat\",\"count\":26,\"children\":[{\"type\":\"box\",\"class\":\"{i %% 3 ? 'faint' : 'star'}\","
                       "\"at\":{\"x\":\"{(i * 37 + 9) %% 97 + 1}\",\"y\":\"{(i * 29 + 5) %% 44 * 2.22222 + 6.66667}\"},"
                       "\"width\":\"{i %% 5 ? 1 : 2}\",\"height\":\"{i %% 5 ? 1 : 2}\"}]},",
                    middle / 100, middle % 100, tall / 100, tall % 100);
    /* On a small board the two curves in ten straight pieces each, under a fifth of a pixel off: cutting a curve takes 2 KB for the moment it is drawn. */
    plug_doc_write(w, look->coarse
        ? "{\"type\":\"path\",\"class\":\"near\",\"at\":[50,50],\"width\":\"100%\",\"height\":\"100%\",\"d\":\"" HILL_PIECES "\",\"view\":[0,0,10,450]},"
          "{\"type\":\"path\",\"class\":\"lit\",\"at\":[50,90],\"width\":\"100%\",\"height\":\"20%\",\"d\":\"" EDGE_PIECES "\",\"view\":[0,0,10,180]},"
        : "{\"type\":\"path\",\"class\":\"near\",\"at\":[50,50],\"width\":\"100%\",\"height\":\"100%\",\"d\":\"M0 45C25 38 75 38 100 45Z\",\"view\":[0,0,100,45]},"
          "{\"type\":\"path\",\"class\":\"lit\",\"at\":[50,90],\"width\":\"100%\",\"height\":\"20%\",\"d\":\"M0 9C25 -1 75 -1 100 9C75 -0.2 25 -0.2 0 9Z\",\"view\":[0,0,100,9]},");
    const int glow = (lesser * 9 + 50) / 100, sun = (lesser * 14 + 500) / 1000;
    plug_doc_writef(w, "{\"type\":\"box\",\"class\":\"glow\",\"at\":[50,84.22],\"width\":%d,\"height\":%d},"
                       "{\"type\":\"box\",\"class\":\"sun\",\"at\":[50,84.22],\"width\":%d,\"height\":%d}]},", glow, glow, sun, sun);
}

/* Which connection there is, in words, so a colour alone never says it. */
static void heading(const look_t *look)
{
    static const char *const words[][2] = {
        [PLUG_LINK_NONE] = {"Choose where to start", "Womit möchtest du starten?"},
        [PLUG_LINK_UP] = {"Connected to %s", "Verbunden mit %s"},
        [PLUG_LINK_LOST] = {"Can't reach %s", "Getrennt von %s"},
    };
    plug_doc_write(look->w, "{\"type\":\"label\",\"text\":\"");
    plug_doc_writef(look->w, words[look->way.link][german()], look->way.title);
    plug_doc_writef(look->w, "\",\"class\":%s,\"at\":[50,%d.%d],\"width\":\"%d%%\"},", look->way.link ? "[\"name\",\"told\"]" : "\"name\"",
                    look->places->heading / 10, look->places->heading % 10, look->round ? 86 : 94);
}

/* What the board is: its shape, its size in millimetres, and the type and icons for both. */
static void board(look_t *look)
{
    if (plug_screen) plug_screen(&look->screen);
    const plug_screen_t *screen = &look->screen;
    look->inks = plug_inks_only && plug_inks_only();
    look->round = screen->round;
    look->portrait = screen->height > screen->width;
    look->short_mm = (look->portrait ? screen->width : screen->height) * 254 / (screen->dpi * 10);
    look->coarse = screen->width <= 320;
    look->small = look->short_mm < 42;
    look->dense = look->round && screen->dpi >= 250;
    look->icon = look->dense ? 30 : look->short_mm < 66 ? 36 : look->short_mm * 55 / 100;
    if (look->small) look->type = look->dense ? &DENSE : look->round || look->portrait ? &NARROW : &SMALL;
    else look->type = look->short_mm > 100 ? &WALL : &LARGE;
}

/* How many apps one line holds. */
static int across(const look_t *look)
{
    if (look->round) return 4;
    const int app = look->small ? look->portrait ? 82 : 110 : look->inks ? 180 : 140, held = look->screen.width * 236 / (look->screen.dpi * app);
    return held < 1 ? 1 : held;
}

static const places_t *places(const look_t *look, bool low)
{
    const int kind = look->round ? ROUND + 2 * look->pill : low ? LOW : USUAL;
    return &PLACES[kind + (look->more && (kind != USUAL || look->small))];   /* each kind's SCROLLED follows it */
}

/* Where everything stands, once the ways and apps are counted. */
static void arrange(look_t *look)
{
    /* The home key lies over the glass: a round one's parts stand above it, any other's document ends there. */
    look->pill = look->round && look->screen.covered;
    if (!look->round) look->screen.height -= look->screen.covered;
    const int tall = look->screen.height * 254 / look->screen.dpi;   /* tenths of a millimetre */
    const bool low = !look->round && tall < 320;
    look->across = across(look);
    const bool more = look->more = look->apps > look->across;
    if (more && look->small && look->portrait) look->across = 3;
    look->line = look->portrait ? 99 : 93;
    if (look->round) look->line = more ? 84 : look->apps * 20 + 3;
    look->places = places(look, low);
    look->card = tall * look->places->cards_height / 1000;
    look->named = !look->round && !(low && more);   /* no name is cut by the circle, or lies under the scroll bar */
}

static void time_and_battery(const look_t *look)
{
    const places_t *at = look->places;
    /* Empty until the panel knows the time: 180 B less held than a `hidden`. */
    plug_doc_writef(look->w, "{\"type\":\"label\",\"id\":\"home_title\",\"text\":\"{g.time.valid ? pad(g.time.hour, 2) : ''}{g.time.valid ? ':' : ''}{g.time.valid ? pad(g.time.minute, 2) : ''}\","
                       "\"class\":\"clock\",\"at\":[50,%d.%d]},", at->clock / 10, at->clock % 10);
    if (look->screen.battery && at->battery)
        plug_doc_writef(look->w, "{\"type\":\"label\",\"id\":\"home_batt\",\"text\":\"{g.batt.level} %%\",\"class\":\"{g.batt.alert ? 'low' : 'batt'}\",\"at\":[50,%d.%d],"
                           "\"hidden\":\"{g.batt.present == 0}\"},", at->battery / 10, at->battery % 10);
}

static const char ROW[] = "{\"type\":\"row\",\"id\":\"%s\",\"at\":[50,%d.%d],\"width\":\"%d%%\",\"height\":\"%d%%\",\"gap\":\"%s\"%s,\"children\":[";

static void ways_row(look_t *look, const cap_plugins_entry_t *stored, size_t held)
{
    const places_t *at = look->places;
    heading(look);
    plug_doc_writef(look->w, ROW, "home_ways", at->cards / 10, at->cards % 10, look->ways < 2 ? 60 : look->round ? 92 : 93, at->cards_height / 10, look->small ? "1.6mm" : "3mm", "");
    offered(true, stored, held, way, look);
    plug_doc_write(look->w, "]},");
}

static void apps_row(look_t *look, const cap_plugins_entry_t *stored, size_t held)
{
    const places_t *at = look->places;
    const int middle = look->ways ? at->apps : at->cards;
    plug_doc_writef(look->w, ROW, "home_apps", middle / 10, middle % 10, look->line, (at->apps_height + 5) / 10, "0.25mm", look->more ? ",\"scroll\":\"x\"" : "");
    offered(false, stored, held, app, look);
    plug_doc_write(look->w, "]},");
    if (look->more && look->round)   /* four whole apps and this: a cut one looks broken, and the scroll bar is below the glass */
        plug_doc_writef(look->w, "{\"type\":\"label\",\"text\":\"\xE2\x80\xA2 \xE2\x80\xA2 \xE2\x80\xA2\",\"at\":[50,%d],\"style\":{\"font\":\"%s\",\"color\":\"accent\"}},", look->pill ? 76 : 92, look->dense ? "title" : "body");
}

static void build(plug_doc_writer_t *w)
{
    cap_plugins_entry_t stored[CAP_PLUGINS_MAX];
    size_t held = stored_apps(stored, &s_drawn);
    s_told = told();
    look_t look = { .w = w, .screen = { .width = 320, .height = 240, .dpi = 167 } };
    board(&look);
    look.ways = offered(true, stored, held, measure, &look);
    look.apps = offered(false, stored, held, measure, &look);
    arrange(&look);

    classes(&look);
    plug_doc_write(w, "\"root\":{\"type\":\"box\",\"width\":\"fill\",\"height\":");
    if (look.screen.covered && !look.round) plug_doc_writef(w, "%d,\"children\":[", look.screen.height);
    else plug_doc_write(w, "\"fill\",\"children\":[");
    sky(&look);
    time_and_battery(&look);
    if (look.ways) ways_row(&look, stored, held);
    if (look.apps) apps_row(&look, stored, held);
    if (!look.ways && !look.apps)
        plug_doc_writef(w, "{\"type\":\"label\",\"id\":\"home_empty\",\"text\":\"%s\",\"at\":[50,65],\"width\":\"80%%\",\"class\":\"name\",\"max-lines\":3},",
                        german() ? "Keine Apps in diesem Panel." : "No apps in this set. Settings names the image it is.");
    plug_doc_write(w, "]}}");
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

/* An app installed or removed by any path while home is up has its tile, or loses it, within two seconds; so has a connection made or
 * lost, and a glass turned. @req PLG-49 */
static void tick(void)
{
    plug_every(2000);
    cap_plugins_entry_t stored[CAP_PLUGINS_MAX];
    uint32_t offered;
    stored_apps(stored, &offered);
    if (offered != s_drawn || told() != s_told) plug_refresh(NULL);
}

const plug_api_t launcher_api = {
    .view  = view,
    .event = event,
    .tick  = tick,
};
