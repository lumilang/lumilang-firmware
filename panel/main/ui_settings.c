/*
 * Device settings, pulled down from the top edge: six entries and one page at a time, each a LumiLang document in the
 * layer `sys_settings`.
 *
 * @req UI-3
 * @req DEV-9
 * @req OTA-18
 * @req UI-211
 *
 * A page's header sits outside its scroller, so the way out never scrolls away (TOUCH.md rule 20). Its rows travel as
 * state arrays an `each` builds, so a page holds the widgets its viewport shows. Wi-Fi hands off to ui_wifi.c.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lvgl.h"

#include "builtin_doc.h"
#include "ctrl_channel.h"
#include "display_options.h"
#include "display_test.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_theme.h"
#include "fps_overlay.h"
#include "navbar.h"
#include "panel.h"
#include "panel_backlight.h"
#include "panel_outputs_esp.h"
#include "screen_confirm.h"
#include "board_io_orient.h"
#include "panel_theme.h"
#include "panel_time.h"
#include "plug.h"
#include "plug_view.h"
#include "power_sleep.h"
#include "power_store.h"

static const char *TAG = "settings";
static const char *const LAYER = "sys_settings";

/* The glyphs the rows and tiles carry; every one is in the faces each image already links. */
#define SIGN_CHEVRON "\xEF\x81\x94"
#define ICON_WIFI    "\xEF\x87\xAB"
#define ICON_DISPLAY "\xEF\x80\xBE"
#define ICON_NAV     "\xEF\x81\xB9"
#define ICON_LANG    "\xEF\x84\x9C"
#define ICON_UPDATE  "\xEF\x80\x99"
#define ICON_ABOUT   "\xEF\x80\x8B"

/* The identity's id, never a secret; absent in an image without the capability. @req SEC-10 */
__attribute__((weak)) esp_err_t cap_ident_id(char out[33]);   // namecheck: ok the capability's own function

static bool s_light = true;
static bool s_up;   /* the layer holds a page: a refused load leaves it false */

/* The sheet handed the screen to the Wi-Fi screen: unset, a back gesture there answers "already home" (DEV-9). */
static bool s_handed_off;

/* Only the panel's own verbs, and they are all prefixed: `sys.` reaches main.c
 * only from a document loaded as the firmware's own (a local load). */
#define VERB_CLOSE      "sys.close"
#define VERB_WIFI       "sys.wifi"
#define VERB_LIGHT      "sys.light"
#define VERB_RESTART    "sys.restart"
#define VERB_NAVIGATION "sys.nav"
#define VERB_OTA        "sys.ota_check"
#define VERB_SOURCE     "sys.source"    /* @req OTA-3: lumilang.ai, server, off, in turn */
#define VERB_FPS        "sys.fps"
#define VERB_SLEEP      "sys.sleep"     /* the sleep field's submit, like the rotation's: the pick arrives as text */
#define VERB_INTERVAL   "sys.checkin"
#define VERB_LOOK       "sys.look"      /* @req UI-194: the theme fields' submits, each pick as text */
#define VERB_THEME_MODE "sys.theme_mode"
#define VERB_DARK_FROM  "sys.dark_from"
#define VERB_LIGHT_FROM "sys.light_from"
#define VERB_LANGUAGE   "sys.language"  /* @req UI-106: which letters the panel's own keyboard types */
#define VERB_CHANNEL        "sys.channel"          /* @req OTA-18 */
#define VERB_CHANNEL_GO     "sys.channel_dev"
#define VERB_CHANNEL_CANCEL "sys.channel_cancel"
#define VERB_CHANNEL_UNPIN  "sys.channel_unpin"
#define VERB_BACK       "sys.page.back"
#define VERB_PAGE       "sys.page."     /* `sys.page.<name>`, one per page below */
#define VERB_ASK_RESTART "sys.page.restart"   /* the only page verb a document names in full */

/* The pages, their documents and the name the `sys.page.<name>` verb carries. One page is up at a time; the stack
 * holds the way back, and three is its depth: the top, an entry, and the second level under it. */
typedef enum { PAGE_TOP, PAGE_DISPLAY, PAGE_NAVIGATION, PAGE_LANGUAGE, PAGE_UPDATES, PAGE_ABOUT,
               PAGE_SERVICE, PAGE_SCREEN, PAGE_ASK, PAGE_COUNT } page_t;

/* One document draws every page but Display, which alone needs more choice fields than a document may hold (8). */
#define PAGE_DOC "sys_settings"
static const struct {
    const char *document, *verb_tail, *title;
} PAGE[PAGE_COUNT] = {
    [PAGE_TOP] =        { PAGE_DOC,     "top",        "Settings" },
    [PAGE_DISPLAY] =    { "sys_display", "display",   "Display" },
    [PAGE_NAVIGATION] = { PAGE_DOC,     "navigation", "Navigation" },
    [PAGE_LANGUAGE] =   { PAGE_DOC,     "language",   "Language" },
    [PAGE_UPDATES] =    { PAGE_DOC,     "updates",    "Updates" },
    [PAGE_ABOUT] =      { PAGE_DOC,     "about",      "About this panel" },
    [PAGE_SERVICE] =    { PAGE_DOC,     "service",    "Service and diagnostics" },
    [PAGE_SCREEN] =     { PAGE_DOC,     "screen",     "Screen setup and tests" },
    [PAGE_ASK] =        { PAGE_DOC,     "ask",        "" },
};

#define PAGE_STACK_DEPTH 3
static page_t s_page;
static page_t s_stack[PAGE_STACK_DEPTH];
static int s_stacked;

/* The state a page reads, written as JSON into `text`; a value that does not fit is cut and said, never overrun. */
typedef struct {
    char *text;
    size_t room;
    size_t used;
    bool full;
} state_writer_t;

static void put(state_writer_t *writer, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void put(state_writer_t *writer, const char *format, ...)
{
    if (writer->used >= writer->room) return;
    va_list arguments;
    va_start(arguments, format);
    int wrote = vsnprintf(writer->text + writer->used, writer->room - writer->used, format, arguments);
    va_end(arguments);
    if (wrote < 0 || writer->used + (size_t) wrote >= writer->room) {
        writer->full = true;   /* the page would be short of a value: said once, where it bit */
        writer->used = writer->room;
        return;
    }
    writer->used += (size_t) wrote;
}

/* `"key":"value"`, or `"key":null` for NULL, which a document reads as absent. */
static void put_text(state_writer_t *writer, const char *key, const char *value)
{
    const char *comma = writer->used > 1 ? "," : "";
    if (!value) {
        put(writer, "%s\"%s\":null", comma, key);
        return;
    }
    char escaped[6 * 64 + 8];   /* a store address's or an SSID's every byte may escape to six */
    lumilang_json_escape(escaped, sizeof escaped, value);
    put(writer, "%s\"%s\":\"%s\"", comma, key, escaped);
}

static void put_number(state_writer_t *writer, const char *key, int value)
{
    put(writer, "%s\"%s\":%d", writer->used > 1 ? "," : "", key, value);
}

/* A list of rows as one state key: `list_open` writes `,"rows":[`, each row writes itself, `list_close` the `]`. */
typedef struct {
    state_writer_t *writer;
    const char *key;
    int rows;
    bool written;
} row_list_t;

static row_list_t list_open(state_writer_t *writer, const char *key)
{
    put(writer, "%s\"%s\":[", writer->used > 1 ? "," : "", key);
    return (row_list_t) { .writer = writer, .key = key };
}

/* The list's `]` and its count: a container whose list is empty is not drawn, so it is no gap in the page either. */
static void list_close(row_list_t *list)
{
    put(list->writer, "],\"%s_n\":%d", list->key, list->rows);
}

/* A row that opens a page or acts: its name, what it stands at, and the sign that says what a tap does. */
static void row_write(row_list_t *list, const char *name, const char *value, const char *sign, const char *verb,
                      int selected)
{
    char name_json[6 * 64 + 8], value_json[6 * 64 + 8];
    lumilang_json_escape(name_json, sizeof name_json, name ? name : "");
    lumilang_json_escape(value_json, sizeof value_json, value ? value : "");
    put(list->writer, "%s{\"name\":\"%s\",\"value\":\"%s\",\"sign\":\"%s\",\"verb\":\"%s\"%s}",
        list->written ? "," : "", name_json, value_json, sign ? sign : "", verb ? verb : "",
        selected ? ",\"sel\":1" : "");
    list->written = true;
    list->rows++;
}

/* A name and a value that cannot be tapped: the information card every page shows facts in. */
static void fact(row_list_t *list, const char *name, const char *value)
{
    char value_json[6 * 64 + 8];
    lumilang_json_escape(value_json, sizeof value_json, value ? value : "");
    put(list->writer, "%s{\"name\":\"%s\",\"value\":\"%s\"}", list->written ? "," : "", name, value_json);
    list->written = true;
    list->rows++;
}

/* A setting changed where it stands: the whole row is the target and the switch says which way it is. */
static void switch_row(row_list_t *list, const char *name, bool on, const char *verb)
{
    put(list->writer, "%s{\"name\":\"%s\",\"on\":%d,\"verb\":\"%s\"}", list->written ? "," : "", name, on ? 1 : 0, verb);
    list->written = true;
    list->rows++;
}

/* An entry of the top level: its icon, its name and what it stands at now; a `whole` one spans the page. */
static void tile(row_list_t *list, const char *icon, const char *name, const char *value, const char *verb, bool whole)
{
    char value_json[6 * 64 + 8];
    lumilang_json_escape(value_json, sizeof value_json, value ? value : "");
    put(list->writer, "%s{\"icon\":\"%s\",\"name\":\"%s\",\"value\":\"%s\",\"verb\":\"%s\"%s}",
        list->written ? "," : "", icon, name, value_json, verb, whole ? ",\"whole\":1" : "");
    list->written = true;
    list->rows++;
}

/* The page's bottom room: the bar as navbar_apply() told LumiLang, in document pixels, and whether the edge pill is up. */
static void put_bar(state_writer_t *writer)
{
    put_number(writer, "bar", LUMILANG_UNPX(lumilang_screen().bar_inset));
    put_number(writer, "pill", navbar_mode() == NAV_EDGE);
}

/* @req UI-120. What the light is, said as a fact of this board: a board that does not dim says so, and the bench has no light at all. */
static const char *light_text(void)
{
    if (panel_backlight_dims()) return "dims";
#if PANEL_SIM
    return "none on this board";
#else
    return s_light ? "on, no dimming" : "off, no dimming";
#endif
}

/* @req PWR-3. The check-in intervals a page offers; the server may set others and the field then marks none. */
static const struct {
    const char *label;
    uint32_t seconds;
} INTERVAL_CHOICE[] = { { "5 min", 300 }, { "15 min", 900 }, { "1 hour", 3600 }, { "4 hours", 14400 } };
#define INTERVAL_CHOICES ((int) (sizeof INTERVAL_CHOICE / sizeof INTERVAL_CHOICE[0]))

/* The stored sleep mode or interval as its field says it; NULL for a stored interval the field does not offer. */
static const char *power_text(bool sleep)
{
    power_config_t config;
    power_store_load(&config);
    if (sleep) return config.mode == POWER_MODE_DEEP ? "deep" : "off";
    for (int index = 0; index < INTERVAL_CHOICES; index++)
        if (INTERVAL_CHOICE[index].seconds == config.interval_seconds) return INTERVAL_CHOICE[index].label;
    return NULL;
}

/* An elapsed time in the s/min/h/d shape both the uptime and the update check use. */
static void say_elapsed(char *out, size_t room, int64_t seconds, const char *suffix)
{
    if (seconds < 90) {
        snprintf(out, room, "%d s%s", (int) seconds, suffix);
    } else if (seconds < 60 * 90) {
        snprintf(out, room, "%d min%s", (int) (seconds / 60), suffix);
    } else if (seconds < 48 * 3600) {
        snprintf(out, room, "%d h%s", (int) (seconds / 3600), suffix);
    } else {
        snprintf(out, room, "%d d%s", (int) (seconds / 86400), suffix);
    }
}

/* The network this panel is on, named as a person would name it. */
static void network_text(char *out, size_t room)
{
    char ssid[33] = "";
    bool up = panel_wifi_is_connected();
    if (up) panel_wifi_ssid(ssid, sizeof ssid);
    snprintf(out, room, "%s", up ? ssid : panel_wifi_have_creds() ? "Not connected" : "No network set up");
}

/* The clock, read once when the page opens and not on a timer (UI-13): opening it again is the refresh. */
static void clock_text(char *out, size_t room)
{
    time_t now = panel_time_clock();
    struct tm calendar;
    localtime_r(&now, &calendar);
    strftime(out, room, "%d %b %Y   %H:%M", &calendar);
}

/* Where the clock came from and how long the panel has been up, one line for the service page. */
static void clock_source_text(char *out, size_t room)
{
    char uptime[16];
    say_elapsed(uptime, sizeof uptime, esp_timer_get_time() / 1000000, "");
    panel_time_state_t clock = panel_time_state();
    static const char *const sources[] = { "Set by hand", "NTP", "The server" };   /* HA-40: by panel_time_source_t */
    _Static_assert(PANEL_TIME_FROM_SERVER == sizeof sources / sizeof *sources - 1, "one name per source");
    if (clock == PANEL_TIME_SYNCED) snprintf(out, room, "%s", sources[panel_time_source()]);
    else snprintf(out, room, "%s", clock == PANEL_TIME_WAITING ? "No answer yet" : "Never asked");
}

/* @req OTA-3. The stored source of updates, "The server decides" while a server manages the panel (OTA-24). */
static const char *source_label(void)
{
    if (panel_ota_source() != UPDATE_SOURCE_SITE) return panel_ota_source_name();
    return panel_ota_managed() ? "The server decides" : "lumilang.ai";
}

<<<<<<< ours
/* @req OTA-3. The update row: when the panel last asked, and under it how that ended. */
static void put_update(state_writer_t *writer)
{
    char checked[24], ended[96];
    bool again = false;
    int64_t since = panel_ota_seconds_since_check();
    const char *words = panel_ota_outcome(&again);
    if (panel_ota_in_progress()) snprintf(checked, sizeof checked, "checking..."), words = "";
    else if (since < 0) snprintf(checked, sizeof checked, "never");
    else say_elapsed(checked, sizeof checked, since, " ago");
    put_text(writer, "update", checked);
    snprintf(ended, sizeof ended, "%s%s", words, again ? ", tried again later" : "");
    put_text(writer, "update_note", ended);
}

/* What this image is. `held` beside the version while the watch holds it (OTA-5); the store's
 * origin without its scheme, cut in the middle where it is long, since host and channel sit at the two ends. */
static void put_image(state_writer_t *writer)
{
    put_update(writer);
    put_text(writer, "source", source_label());
=======
/* When the panel last looked for an update, as the Updates page says it. */
static void checked_text(char *out, size_t room)
{
    int64_t since = panel_ota_seconds_since_check();
    if (panel_ota_in_progress()) snprintf(out, room, "Looking for an update now.");
    else if (since < 0) snprintf(out, room, "This panel has not looked for an update yet.");
    else {
        char elapsed[24];
        say_elapsed(elapsed, sizeof elapsed, since, "");
        snprintf(out, room, "Last looked %s ago.", elapsed);
    }
}
>>>>>>> theirs

/* This image's version, with a note while a hand build is held (OTA-5). */
static void version_text(char *out, size_t room)
{
    const esp_app_desc_t *description = esp_app_get_description();
    snprintf(out, room, "%s%s", description && description->version[0] ? description->version : "?",
             panel_ota_held() ? " (held)" : "");
}

/* The store's address without its scheme, cut in the middle where it is long, since host and channel sit at the two ends. */
static void store_text(char *out, size_t room)
{
    const char *origin = panel_store_origin();
    origin += !strncmp(origin, "https://", 8) ? 8 : !strncmp(origin, "http://", 7) ? 7 : 0;
    snprintf(out, room, "%s", origin);
    if (strlen(out) > 30) {
        memmove(out + 14, "...", 3);
        memmove(out + 17, origin + strlen(origin) - 13, 14);
    }
}

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. The channel this image follows, in the words the Updates page uses. */
static const char *channel_label(void)
{
    const char *channel = panel_ota_channel();
    return panel_ota_held() ? "A hand build, held" : panel_ota_in_progress() ? "Checking..."
           : !strcmp(channel, "stable") ? "Production" : !strcmp(channel, "dev") ? "Development" : channel;
}

enum { ASK_NONE, ASK_DEVELOPMENT, ASK_UNPIN, ASK_RESTART, ASK_FORGET };
static int s_asking;                     /* which question the ask page is showing */
static const char *s_channel_say = "";   /* why the last switch did not happen, a literal; cleared when a page opens */
#else
enum { ASK_NONE, ASK_RESTART, ASK_FORGET };
static int s_asking;
#endif

/* ----------------------------------------------------------------------------------------- what each page says -- */

/* @req UI-194. The look, and on colour glass the mode, the schedule's times while scheduled and the sun's while by the sun. */
static void put_theme(state_writer_t *writer)
{
    const theme_choice_t *choice = plug_view_theme_choice();
    const theme_server_t *server = plug_view_theme_server();
    put_text(writer, "look", lumilang_theme_cfg()->direction);
    if (panel_display_is_epd()) return;
    put_text(writer, "theme_mode", theme_mode_name(choice->mode));
    if (choice->mode == THEME_BY_SCHEDULE)
        put(writer, ",\"dark_from\":\"" THEME_CLOCK_FORMAT "\",\"light_from\":\"" THEME_CLOCK_FORMAT "\"",
            THEME_CLOCK(choice->dark_from), THEME_CLOCK(choice->light_from));
    else if (choice->mode == THEME_BY_SUN && server->sunrise == THEME_NO_MINUTE)
        put_text(writer, "sun", "The server has sent no sun times yet.");
    else if (choice->mode == THEME_BY_SUN)
        put(writer, ",\"sun\":\"" THEME_CLOCK_FORMAT " to " THEME_CLOCK_FORMAT "\"",
            THEME_CLOCK(server->sunrise), THEME_CLOCK(server->sunset));
}

/* What the Display, Navigation and Language tiles say this panel stands at, in the words their own pages use. */
static const char *mode_title(void)
{
    static const char *const TITLES[] = { "Server", "Light", "Dark", "Sun", "Times" };
    _Static_assert(THEME_BY_SCHEDULE == sizeof TITLES / sizeof *TITLES - 1, "one title per theme mode");
    return TITLES[plug_view_theme_choice()->mode];
}

static const char *nav_title(void)
{
    static const char *const TITLES[] = { [NAV_GESTURE] = "Gestures", [NAV_BUTTONS] = "Bar", [NAV_EDGE] = "Button" };
    return TITLES[navbar_mode()];
}

static const char *language_title(void)
{
    static const struct { const char *tag, *title; } NAMES[] = {
        { "en", "English" }, { "de", "Deutsch" }, { "fr", "Francais" }, { "it", "Italiano" }, { "es", "Espanol" } };
    char tag[8];
    panel_pref_language_load(tag, sizeof tag);
    for (size_t index = 0; index < sizeof NAMES / sizeof NAMES[0]; index++)
        if (!strcmp(NAMES[index].tag, tag)) return NAMES[index].title;
    return tag[0] ? "English" : "English";
}

/* The brightness slider, where the board has one to show. @req UI-120 */
static void put_level(state_writer_t *writer)
{
    if (panel_backlight_dims()) put_number(writer, "level", panel_backlight_level());
}

/* The top level: brightness first, then the six entries, each saying what it stands at. Wi-Fi and Display span the page:
 * on a glass drawn mirrored a tap lands at its mirror image, and Display is the way to the fix. @req WEB-106 */
static void page_top(state_writer_t *writer)
{
    put_level(writer);
    char network[40], version[48];
    network_text(network, sizeof network);
    version_text(version, sizeof version);
    version[strcspn(version, "+")] = 0;   /* the build's own part is on the page: a tile has no room for it */
    row_list_t list = list_open(writer, "tiles");
    tile(&list, ICON_WIFI, "Wi-Fi", network, VERB_WIFI, true);   /* the Wi-Fi screen is its own, not a page of this layer */
    tile(&list, ICON_DISPLAY, "Display", mode_title(), VERB_PAGE "display", true);
    tile(&list, ICON_NAV, "Navigation", nav_title(), VERB_PAGE "navigation", false);
    tile(&list, ICON_LANG, "Language", language_title(), VERB_PAGE "language", false);
#if PANEL_UPDATE_CHANNEL
    tile(&list, ICON_UPDATE, "Updates", channel_label(), VERB_PAGE "updates", false);
#else
    tile(&list, ICON_UPDATE, "Updates", source_label(), VERB_PAGE "updates", false);
#endif
    tile(&list, ICON_ABOUT, "About", version, VERB_PAGE "about", false);
    list_close(&list);
}

/* Everything about the glass: brightness, light or dark, the look, the turn, and the way to the installer's pages. */
static void page_display(state_writer_t *writer)
{
    put_level(writer);
    put_theme(writer);
    board_io_orientation_t turn;
    if (panel_orient_live_capable() && panel_orient_state(&turn))
        put(writer, ",\"rotation\":\"%d\"", turn.degrees);   /* @req UI-115 @req UI-18 */
    if (panel_display_is_epd()) {   /* @req PWR-3: only a panel that can sleep, an e-paper one */
        put_text(writer, "sleep", power_text(true));
        put_text(writer, "checkin", power_text(false));
    }
    row_list_t list = list_open(writer, "rows");
#if !PANEL_SIM
    if (!panel_backlight_dims()) row_write(&list, "Backlight", light_text(), "", VERB_LIGHT, 0);
#endif
    if (display_test_available(panel_display_is_epd()) || display_options_available() || panel_touch_test_available())
        row_write(&list, "Screen setup and tests", "", SIGN_CHEVRON, VERB_PAGE "screen", 0);
    list_close(&list);
}

/* How a person goes back and home, with a sentence saying what the chosen way does. */
static void page_navigation(state_writer_t *writer)
{
    static const char *const SAYS[] = {
        [NAV_GESTURE] = "Swipe in from an edge: left or right goes back, bottom goes home, top opens settings.",
        [NAV_BUTTONS] = "A bar along the bottom carries back, home and settings.",
        [NAV_EDGE] = "One button at the bottom edge: a tap goes home, a hold shows back and settings.",
    };
    put_text(writer, "navigation", navbar_mode_name(navbar_mode()));
    put_text(writer, "note", SAYS[navbar_mode()]);
}

/* @req UI-106. Which letters the panel's own keyboard types; the panel's own words follow in a later change. */
static void page_language(state_writer_t *writer)
{
    char tag[8];
    panel_pref_language_load(tag, sizeof tag);
    put_text(writer, "language", tag);
    put_text(writer, "note", "The keyboard types the letters of this language. The panel's own words are English.");
}

/* @req OTA-3 @req OTA-18. What this image is, when it last looked, and where its updates come from. */
static void page_updates(state_writer_t *writer)
{
    char version[48], checked[48];
    version_text(version, sizeof version);
    checked_text(checked, sizeof checked);
    row_list_t facts = list_open(writer, "facts");
    fact(&facts, "Version", version);
    fact(&facts, "App set", g_plug_set_id);
    list_close(&facts);
    /* What a channel switch answered outranks the last check: it is the newer news, and one note is drawn. */
    const char *note = checked;
    if (panel_ota_rolled_back()[0]) note = "The last try failed, so the earlier firmware is back.";   /* @req OTA-18 */
#if PANEL_UPDATE_CHANNEL
    if (s_channel_say[0]) note = s_channel_say;
#endif
    put_text(writer, "note", note);
    put_text(writer, "go", "Check for updates");
    put_text(writer, "go_verb", VERB_OTA);
    row_list_t list = list_open(writer, "rows");
    row_write(&list, "Updates from", source_label(), SIGN_CHEVRON, VERB_SOURCE, 0);
#if PANEL_UPDATE_CHANNEL
    row_write(&list, "Update channel", channel_label(), SIGN_CHEVRON, VERB_CHANNEL, 0);
#endif
    list_close(&list);
}

/* What this panel is: the facts a person or a support call needs, then the way to the service page and to Restart. */
static void page_about(state_writer_t *writer)
{
    char network[40], version[48], clock[32], uptime[16];
    network_text(network, sizeof network);
    version_text(version, sizeof version);
    clock_text(clock, sizeof clock);
    say_elapsed(uptime, sizeof uptime, esp_timer_get_time() / 1000000, "");
    char identity[33] = "";
    if (cap_ident_id && cap_ident_id(identity) != ESP_OK) identity[0] = '\0';
    row_list_t facts = list_open(writer, "facts");
    if (identity[0]) fact(&facts, "Panel ID", identity);
    fact(&facts, "Firmware", version);
    fact(&facts, "App set", g_plug_set_id);
    fact(&facts, "Wi-Fi", network);
    const char *link = ctrl_link_state();   /* printable ASCII already (cap_control_link_set()) */
    fact(&facts, "Server", link ? link : "No server");
    fact(&facts, "Time", clock);
    fact(&facts, "Running for", uptime);
    list_close(&facts);
    row_list_t list = list_open(writer, "rows");
    if (ui_server_available()) row_write(&list, "Join a server", "", SIGN_CHEVRON, "sys.server", 0);   /* @req PROV-2 */
    if (ui_server_forgettable()) row_write(&list, "Forget this server", "", SIGN_CHEVRON, "sys.server.forget", 0);   /* @req SEC-36 */
    row_write(&list, "Service and diagnostics", "", SIGN_CHEVRON, VERB_PAGE "service", 0);
    list_close(&list);
    put_text(writer, "restart", "Restart the panel");
}

/* What support asks for and a normal user never opens. */
static void page_service(state_writer_t *writer)
{
    char source[32], store[64];
    clock_source_text(source, sizeof source);
    store_text(store, sizeof store);
    row_list_t facts = list_open(writer, "facts");
    fact(&facts, "Time from", source);
    fact(&facts, "App store", store);
    list_close(&facts);
    row_list_t list = list_open(writer, "switches");
    switch_row(&list, "Frame rate chart", fps_overlay_enabled(), VERB_FPS);   /* @req UI-33 */
    list_close(&list);
}

/* The installer's pages, kept one level below Display, each change still confirmed on the glass. */
static void page_screen(state_writer_t *writer)
{
    put_text(writer, "note", "Every change here is confirmed on the glass before it is kept.");
    row_list_t list = list_open(writer, "rows");
    if (display_test_available(panel_display_is_epd()))
        row_write(&list, "Display test", "", SIGN_CHEVRON, "sys.dtest", 0);   /* @req UI-118 */
    if (panel_touch_test_available())
        row_write(&list, "Touch test", "", SIGN_CHEVRON, "sys.touchtest", 0);   /* @req HW-191 */
    if (display_options_available())
        row_write(&list, "Picture and touch options", "", SIGN_CHEVRON, "sys.display", 0);   /* @req UI-119 */
    list_close(&list);
}

/* A question that another tap cannot undo: its own page, the action last and outlined in `danger`. @req OTA-18 */
static void page_ask(state_writer_t *writer)
{
    put_text(writer, "no", "Cancel");
    put_text(writer, "no_verb", s_asking == ASK_FORGET ? "sys.server.forget_cancel"
                                : s_asking == ASK_RESTART ? VERB_BACK : VERB_CHANNEL_CANCEL);
    if (s_asking == ASK_FORGET) {   /* @req SEC-36 */
        put_text(writer, "title", "Server");
        put_text(writer, "question", "Forget this server?");
        put_text(writer, "why", "The login is erased and the panel restarts, ready to join a server again.");
        put_text(writer, "yes", "Forget this server");
        put_text(writer, "yes_verb", "sys.server.forget_go");
        return;
    }
    if (s_asking == ASK_RESTART) {
        put_text(writer, "title", "Restart");
        put_text(writer, "question", "Restart this panel?");
        put_text(writer, "why", "The screen goes dark for about half a minute. Nothing you have set is lost.");
        put_text(writer, "yes", "Restart the panel");
        put_text(writer, "yes_verb", VERB_RESTART);
        return;
    }
#if PANEL_UPDATE_CHANNEL
    if (s_asking == ASK_UNPIN) {
        char pinned[128];
        panel_store_channel(pinned, sizeof pinned);
        size_t origin = strlen(panel_store_origin());
        const char *tail = !strncmp(pinned, panel_store_origin(), origin) ? pinned + origin : pinned;
        put_text(writer, "title", "Update channel");
        put_text(writer, "question", "Return to Production firmware?");
        char why[200];
        snprintf(why, sizeof why, "This panel follows %s. Production firmware replaces it at the next update.",
                 strlen(tail) > 30 ? tail + strlen(tail) - 30 : tail);
        put_text(writer, "why", why);
        put_text(writer, "yes", "Return to Production");
        put_text(writer, "yes_verb", VERB_CHANNEL_UNPIN);
        return;
    }
    put_text(writer, "title", "Update channel");
    put_text(writer, "question", "Switch to Development firmware?");
    put_text(writer, "why", "Development firmware is unreviewed and can restart this panel. The developer's server can "
                            "update it and reads its log, which names your Wi-Fi network. A failed start returns the "
                            "previous firmware; an older one needs USB.");
    put_text(writer, "yes", "Switch to Development");
    put_text(writer, "yes_verb", VERB_CHANNEL_GO);
#endif
}

/* Every value the page shows, as one state; NULL with no memory for it. */
/* A page is patched over the one before it, not built again, and a merge patch only ever sets what it names: a key
   the new page leaves out would keep the old page's value. So every key the document can read is written, with null
   where this page has none - the merge patch's way of removing one - and an empty list where it holds no rows. */
static const char *const PAGE_KEYS[] = {
    "title", "back", "question", "why", "no", "no_verb", "yes", "yes_verb", "restart", "note", "go", "go_verb",
    "level", "navigation", "language", "theme_mode", "look", "rotation", "sleep", "checkin", "sun", "dark_from",
    "light_from",
};
static const char *const PAGE_LIST_KEYS[] = { "facts", "rows", "switches", "tiles" };

static bool holds_key(const state_writer_t *writer, const char *key)
{
<<<<<<< ours
    enum { STATE_ROOM = 1296 };   /* every value at its longest, the SSID escaped */
=======
    char token[24];
    snprintf(token, sizeof token, "\"%s\":", key);
    return strstr(writer->text, token) != NULL;
}

static void fill_absent_keys(state_writer_t *writer)
{
    for (unsigned key = 0; key < sizeof PAGE_KEYS / sizeof PAGE_KEYS[0]; key++)
        if (!holds_key(writer, PAGE_KEYS[key])) put_text(writer, PAGE_KEYS[key], NULL);
    for (unsigned key = 0; key < sizeof PAGE_LIST_KEYS / sizeof PAGE_LIST_KEYS[0]; key++)
        if (!holds_key(writer, PAGE_LIST_KEYS[key]))
            put(writer, "%s\"%s\":[],\"%s_n\":0", writer->used > 1 ? "," : "", PAGE_LIST_KEYS[key],
                PAGE_LIST_KEYS[key]);
}

static char *page_state(page_t page)
{
    enum { STATE_ROOM = 2048 };   /* the longest page (About) at its longest values, each escaped, and a null for every key it leaves out */
>>>>>>> theirs
    state_writer_t writer = { .text = malloc(STATE_ROOM), .room = STATE_ROOM };
    if (!writer.text) return NULL;
    put(&writer, "{");
    put_bar(&writer);
    if (page != PAGE_ASK) put_text(&writer, "title", PAGE[page].title);   /* a question writes its own */
    if (page != PAGE_TOP) put_number(&writer, "back", 1);   /* the header shows Back instead of Home and Close */
    switch (page) {
    case PAGE_TOP:        page_top(&writer); break;
    case PAGE_DISPLAY:    page_display(&writer); break;
    case PAGE_NAVIGATION: page_navigation(&writer); break;
    case PAGE_LANGUAGE:   page_language(&writer); break;
    case PAGE_UPDATES:    page_updates(&writer); break;
    case PAGE_ABOUT:      page_about(&writer); break;
    case PAGE_SERVICE:    page_service(&writer); break;
    case PAGE_SCREEN:     page_screen(&writer); break;
    case PAGE_ASK:        page_ask(&writer); break;
    case PAGE_COUNT:      break;
    }
    fill_absent_keys(&writer);
    put(&writer, "}");
    if (writer.full) ESP_LOGE(TAG, "the %s page's values did not fit %u bytes of state and were cut",
                              PAGE[page].document, (unsigned) STATE_ROOM);
    return writer.text;
}

/* The one key a pick moved, and the bar and pill a navigation pick may have moved; LUMILANG_ERR_INVALID_STATE means no page
 * is up any more. */
static void patch_text(const char *key, const char *value)
{
    char text[96];
    state_writer_t writer = { .text = text, .room = sizeof text };
    put(&writer, "{");
    put_text(&writer, key, value);
    put_bar(&writer);
    put(&writer, "}");
    if (lumilang_layer_patch(LAYER, text) == LUMILANG_ERR_INVALID_STATE) s_up = false;
}

/* ------------------------------------------------------------------------------------------------- the router -- */

/* Page `page` into the layer; over the same page still up, its scroll stays. A refused load leaves no layer up, so the
 * app stays on the glass (DEV-9). */
static void load_page(page_t page)
{
    char *state = page_state(page);
    lumilang_report_t report;
    lumilang_err_t result = state ? builtin_layer_load_named(LAYER, PAGE[page].document, state, &report) : LUMILANG_ERR_NO_MEM;
    free(state);
    s_up = result == LUMILANG_OK;
    s_page = page;
    if (!s_up) {
        ESP_LOGE(TAG, "the %s page did not render (%s)", PAGE[page].document, esp_err_to_name(result));
        return;
    }
    printf("@@SETTINGS {\"open\":true,\"page\":\"%s\"}\n", PAGE[page].verb_tail);
    fflush(stdout);
}

static void show_page(page_t page)
{
    lumilang_layer_close(LAYER);   /* a new page starts at its top */
    load_page(page);
}

/* A value changed on the page it stands on: the tree stays and only the state is written again. A theme needs load_page(). */
static void reload_page(void)
{
    if (!s_up) return;
    char *state = page_state(s_page);
    if (!state) return;
    lumilang_err_t result = lumilang_layer_patch(LAYER, state);
    free(state);
    if (result != LUMILANG_OK)
        ESP_LOGE(TAG, "the %s page kept its old values (%s)", PAGE[s_page].verb_tail, esp_err_to_name(result));
}

static void go_to(page_t page)
{
    if (s_stacked < PAGE_STACK_DEPTH) s_stack[s_stacked++] = s_page;
    show_page(page);
}

bool ui_settings_back(void)
{
    if (!s_up || !s_stacked) return false;
    if (s_asking == ASK_FORGET) ui_server_forget_drop();   /* @req SEC-36: leaving the question is its Cancel */
    s_asking = ASK_NONE;
    show_page(s_stack[--s_stacked]);
    return true;
}

bool ui_settings_visible(void)
{
    return s_up;
}

bool ui_settings_handed_off(void)
{
    return s_handed_off;
}

void ui_settings_hand_off(void)
{
    s_handed_off = true;
}

void ui_settings_took_back(void)
{
    s_handed_off = false;
}

void ui_settings_hide(void)
{
    if (s_asking == ASK_FORGET) ui_server_forget_drop();
    s_asking = ASK_NONE;
#if PANEL_UPDATE_CHANNEL
    s_channel_say = "";
#endif
    lumilang_layer_close(LAYER);
    s_up = false;
    s_page = PAGE_TOP;
    s_stacked = 0;
}

void ui_settings_show(void)
{
    if (ui_server_forget_asking() && s_asking != ASK_FORGET) {   /* @req SEC-36: ui_server.c asked, so the question shows */
        s_asking = ASK_FORGET;
        go_to(PAGE_ASK);
        return;
    }
    if (!ui_server_forget_asking() && s_asking == ASK_FORGET) {
        s_asking = ASK_NONE;
        if (ui_settings_back()) return;
    }
    show_page(s_up ? s_page : PAGE_TOP);
}

/* ------------------------------------------------------------------------------------------------- the picks -- */

static int s_pick = -1;   /* the turn the field asked for, taken on the next LVGL pass; -1 when it was no number */

/* @req UI-115 @req UI-18 @req HW-70. Applied live, stored once the glass confirms it (HW-73); the turn already in asks nothing. */
/* @glass-hazard UI-18 prior:#302,#411,#413: rotation still reproduces on real glass after four prior "completed" attempts (plug_refresh(NULL), two source-level investigations, a shipped invalidate-calls fix later reverted as confirmed not to fix it) - every one green on host/QEMU, none resolving on the board. See REG-6; retag or remove once a fix is glass-confirmed. */
static void apply_pick(void *unused)
{
    (void) unused;
    board_io_orientation_t now;
    if (!panel_orient_state(&now)) {
        ESP_LOGE(TAG, "no panel is up to say where it is turned - leaving it as it is");
    } else if (s_pick >= 0 && s_pick != now.degrees) {
        esp_err_t result = panel_orient_apply(s_pick, NULL);
        if (result == ESP_OK) {
            result = panel_orient_confirm("settings");
        }
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "rotation did not fully succeed (%s)", esp_err_to_name(result));
        }
    }
    ui_settings_turned();   /* the field says the turn the glass is in, whatever came of the pick */
}

static theme_choice_t s_theme_pick;   /* @req UI-194: worn on the next LVGL pass, outside the field's own event */

/* Loaded again rather than patched: LumiLang rebuilds the retained document on a theme, not a layer's copies of its colours. */
static void apply_theme_pick(void *unused)
{
    (void) unused;
    if (!panel_theme_pick(&s_theme_pick)) ESP_LOGE(TAG, "theme choice not stored");   /* a refused pick is the stored choice: no write */
    if (s_up) load_page(s_page);
}

/* @req UI-194. A pick of a theme field; a time that is not HH:MM changes nothing and the field shows the stored one again. */
static bool theme_pick(const char *verb, const char *pick)
{
    theme_choice_t choice = *plug_view_theme_choice();
    if (!strcmp(verb, VERB_LOOK)) {
        if (pick && strlen(pick) < sizeof choice.look) strcpy(choice.look, pick);
    } else if (!strcmp(verb, VERB_THEME_MODE)) {
        theme_mode_read(pick, &choice.mode);
    } else if (!strcmp(verb, VERB_DARK_FROM)) {
        theme_minutes_read(pick, &choice.dark_from);
    } else if (!strcmp(verb, VERB_LIGHT_FROM)) {
        theme_minutes_read(pick, &choice.light_from);
    } else {
        return false;
    }
    s_theme_pick = choice;
    lv_async_call(apply_theme_pick, NULL);
    return true;
}

/* @req PWR-3. A pick of the sleep or check-in field: stored stamped as the panel's own, applied now, the field patched to what was stored. */
static bool power_pick(const char *verb, const char *pick)
{
    bool sleep = !strcmp(verb, VERB_SLEEP);
    if (!pick || (!sleep && strcmp(verb, VERB_INTERVAL))) {
        return false;
    }
    uint32_t value = (uint32_t) -1;
    if (sleep) {
        value = !strcmp(pick, "deep") ? POWER_MODE_DEEP : !strcmp(pick, "off") ? POWER_MODE_OFF : value;
    }
    for (int index = 0; !sleep && index < INTERVAL_CHOICES; index++) {
        if (!strcmp(pick, INTERVAL_CHOICE[index].label)) {
            value = INTERVAL_CHOICE[index].seconds;
        }
    }
    if (value != (uint32_t) -1 && power_store_set_local(sleep ? POWER_KEY_SLEEP : POWER_KEY_INTERVAL, value)) {
        power_config_changed();
    }
    patch_text(sleep ? "sleep" : "checkin", power_text(sleep));
    return true;
}

/* @req UI-106. A pick of the keyboard's language: stored, and the keyboard types it from the next field on. */
static bool language_pick(const char *verb, const char *pick)
{
    if (strcmp(verb, VERB_LANGUAGE) || !pick) return false;
    if (panel_pref_language_store(pick) != ESP_OK) ESP_LOGE(TAG, "the keyboard language was not stored");
    lumilang_set_keyboard_language(pick);
    patch_text("language", pick);
    return true;
}

/* @req UI-109. A pick of the navigation field: applied and stored at once; a round panel refuses the bar and lands on
 * the edge button, so the page says what was applied and its sentence follows. */
static bool navigation_pick(const char *verb, const char *pick)
{
    if (strcmp(verb, VERB_NAVIGATION) || !pick) return false;
    navbar_apply(navbar_mode_from(pick), !strcmp(lumilang_screen().shape, "round"));
    panel_pref_nav_store(navbar_mode_name(navbar_mode()));
    plug_refresh(NULL);   /* the bar inset is read at the app's next load */
    reload_page();
    return true;
}

bool ui_settings_text(const char *verb, const char *pick)
{
    if (verb && (power_pick(verb, pick) || theme_pick(verb, pick) || language_pick(verb, pick) ||
                 navigation_pick(verb, pick))) {
        return true;
    }
    if (!verb || strcmp(verb, SETTINGS_VERB_ROTATE)) {
        return false;
    }
    char *end = NULL;
    long degrees = pick ? strtol(pick, &end, 10) : 0;
    s_pick = end && end != pick && !*end ? (int) degrees : -1;
    lv_async_call(apply_pick, NULL);   /* the field is still inside its own event, and a turn loads the page again */
    return true;
}

/* @req UI-120. The slider's level, kept at once; no page shows another value of it. */
bool ui_settings_value(const char *verb, double value)
{
    if (!verb || strcmp(verb, SETTINGS_VERB_BRIGHTNESS)) {
        return false;
    }
    int level = (int) (value + 0.5);
    panel_backlight_set(level < 1 ? 1 : level);
    return true;
}

/* A turn changes the glass, so the page is loaded again for it rather than patched. */
void ui_settings_turned(void)
{
    if (s_up) load_page(s_page);
    display_options_turned();   /* @req UI-119 */
}

/* ----------------------------------------------------------------------------------------------- the dispatch -- */

/* `sys.page.<name>`: the page that verb names, or PAGE_COUNT when it names none. */
static page_t page_named(const char *verb)
{
    if (strncmp(verb, VERB_PAGE, strlen(VERB_PAGE))) return PAGE_COUNT;
    const char *tail = verb + strlen(VERB_PAGE);
    for (int page = 0; page < PAGE_COUNT; page++)
        if (!strcmp(PAGE[page].verb_tail, tail)) return (page_t) page;
    return PAGE_COUNT;
}

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. A tap on the channel row, a confirm or its cancel. The ask itself is panel_ota.c's; what it refuses is
 * said on the Updates page the question came from. */
static bool channel_event(const char *verb)
{
    s_channel_say = "";
    if (!strcmp(verb, VERB_CHANNEL)) {
        const char *channel = panel_ota_channel();
        s_asking = !strcmp(channel, "stable") ? ASK_DEVELOPMENT
                   : !strcmp(channel, "pinned") && !panel_ota_held() ? ASK_UNPIN : ASK_NONE;
        if (!s_asking) {
            /* NULL is no refusal: the switch started, and the page says only what a refusal answered. */
            const char *refused = panel_ota_channel_ask("stable");
            s_channel_say = refused ? refused : "";
            reload_page();
        } else {
            go_to(PAGE_ASK);
        }
    } else if (!strcmp(verb, VERB_CHANNEL_GO) || !strcmp(verb, VERB_CHANNEL_UNPIN)) {
        bool unpin = !strcmp(verb, VERB_CHANNEL_UNPIN);
        s_asking = ASK_NONE;
        const char *answer = unpin ? panel_ota_unpin() : panel_ota_channel_ask("dev");
        s_channel_say = answer ? answer : "";
        ui_settings_back();
    } else if (!strcmp(verb, VERB_CHANNEL_CANCEL)) {
        s_asking = ASK_NONE;
        ui_settings_back();
    } else {
        return false;
    }
    return true;
}
#endif

/* The verb dispatch itself. */
/* The verbs that take the glass somewhere else: a page, the way out, Wi-Fi's own screen, a restart's question. */
static bool dispatch_route(const char *verb)
{
    page_t page = page_named(verb);
    if (page != PAGE_COUNT) {
        go_to(page);
        return true;
    }
    if (!strcmp(verb, VERB_BACK)) {
        if (!ui_settings_back()) ui_settings_hide();
        return true;
    }
    if (!strcmp(verb, VERB_CLOSE)) {
        ui_settings_hide();
        return true;
    }
    if (!strcmp(verb, VERB_WIFI)) {
        /* The provisioning screen loads a screen of its own, so the page comes off first. */
        ui_settings_hide();
        ui_wifi_show();
        return true;
    }
    if (!strcmp(verb, VERB_ASK_RESTART)) {
        s_asking = ASK_RESTART;
        go_to(PAGE_ASK);
        return true;
    }
    return false;
}

/* The verbs that change something and leave the page up, patched to what was stored. */
static bool dispatch_setting(const char *verb)
{
    if (!strcmp(verb, VERB_LIGHT)) {
#if PANEL_SIM
        ESP_LOGI(TAG, "no backlight on the bench");
#else
        s_light = !s_light;
        panel_display_backlight(s_light);
        reload_page();
#endif
        return true;
    }
    if (!strcmp(verb, VERB_OTA)) {
<<<<<<< ours
        /* One OTA path, asked from this sheet; ui_settings_service() keeps the row at what it is doing. */
        ESP_LOGI(TAG, "checking for an update from the settings sheet");
=======
        /* One OTA path, asked from the Updates page. Not patched: a check only just started has
         * not finished, and the page's line is read at the next open. */
        ESP_LOGI(TAG, "checking for an update from the Updates page");
>>>>>>> theirs
        panel_ota_start(NULL);
        return true;
    }
    if (!strcmp(verb, VERB_SOURCE)) {
        panel_ota_source_set((update_source_t) ((panel_ota_source() + 1) % UPDATE_SOURCE_COUNT));
        reload_page();
        return true;
    }
    if (!strcmp(verb, VERB_FPS)) {
        bool on = !fps_overlay_enabled();
        fps_overlay_set_enabled(on);
        panel_pref_fps_store(on);
        reload_page();
        return true;
    }
    if (!strcmp(verb, VERB_RESTART)) {
        ESP_LOGW(TAG, "restarting from the Restart question");
        panel_restart_planned();
        return true;
    }
#if PANEL_UPDATE_CHANNEL
    return channel_event(verb);
#else
    return false;
#endif
}

static bool dispatch_verb(const char *verb)
{
    return verb && (dispatch_route(verb) || dispatch_setting(verb));
}

bool ui_settings_event(const char *verb)
{
    return dispatch_verb(verb);
}

<<<<<<< ours
/* The open sheet follows a check: `checking...` while it runs, then how it ended. @req OTA-3 */
static void follow_check(void)
{
    static const char *shown;
    static bool was_busy, was_again;
    bool again = false, busy = panel_ota_in_progress();
    const char *words = busy ? "" : panel_ota_outcome(&again);   /* a download's percents move nothing here */
    if (!s_up || (words == shown && busy == was_busy && again == was_again)) return;
    shown = words;
    was_busy = busy;
    was_again = again;
    char text[192];
    state_writer_t writer = { .text = text, .room = sizeof text };
    put(&writer, "{");
    put_update(&writer);
    put(&writer, "}");
    lumilang_layer_patch(LAYER, text);
}

/* @req OTA-18. A switch ends on the OTA task; the open sheet is rebuilt with how it ended, once per switch. */
=======
/* @req OTA-18. A switch ends on the OTA task; an open Updates page is rebuilt with how it ended, once per switch. */
>>>>>>> theirs
void ui_settings_service(void)
{
    follow_check();
#if PANEL_UPDATE_CHANNEL
    static uint32_t seen;
    bool ended = seen != panel_ota_channel_serial();
    seen = panel_ota_channel_serial();
    if (ended && ui_settings_visible()) {
        const char *note = panel_ota_channel_note();
        s_channel_say = note ? note : "";   /* the page reads it as a string, and no note is "" */
        if (s_asking == ASK_DEVELOPMENT || s_asking == ASK_UNPIN) ui_settings_back(); else reload_page();
    }
#endif
}
