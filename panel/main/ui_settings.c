/*
 * Device settings, pulled down from the top edge.
 *
 * @req UI-3
 * @req DEV-9
 *
 * Panel-owned rather than a plugin, for the same reason the gestures are: it
 * has to exist in every image, including one with no set composed into it at
 * all. A settings screen that is a plugin is a settings screen that is missing
 * from exactly the images most likely to need one.
 *
 * It draws itself with LumiLang, into a container on the display's top layer.
 * Three things follow from that and all three are the point:
 *
 *  - it survives lv_screen_load(), so pulling it down over an app does not
 *    disturb the app, and closing it puts the app back untouched. Nothing is
 *    re-rendered and no plugin is stopped. What that never bought, and was
 *    read for years as though it did, is a skipped draw: LVGL applies its
 *    occlusion optimisation to the active screen and draws the top layer
 *    unconditionally, so until UI-22 the app underneath was rendered again
 *    for every invalid area of every frame this sheet dirtied - and this is
 *    the one scrolling view in the application, so a scroll dirties all of
 *    it. The sheet still does not move; the app's widgets beneath it are
 *    hidden while it is up. See cover_app() - which explains why it is the
 *    screen's children and never the screen - and research/settings-scroll.md.
 *  - it is one more LumiLang document, so it is laid out by the same renderer,
 *    themed by the same tokens, and reported by the same tree dump that
 *    lumilang/uicheck.py reads. A settings screen hand-built out of LVGL calls
 *    would be the one screen in the fleet nothing could check.
 *  - what it shows is read live at open time, not cached, so it cannot report
 *    a network state the panel left behind ten minutes ago.
 *
 * The Wi-Fi row hands off to ui_wifi.c rather than growing a second network
 * UI. There is one screen in this application that knows how to scan, ask for
 * a passphrase and store it, and a settings panel that reimplemented any part
 * of that would be a second place for the two to disagree about what this
 * board is joined to.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lvgl.h"

#include "ctrl_channel.h"
#include "lumilang.h"
#include "fps_overlay.h"
#include "navbar.h"
#include "panel.h"
#include "panel_time.h"
#include "plug.h"

static const char *TAG = "settings";

/* The whole document, built in one pass. Measured rather than guessed, on the
 * hardware path - the branch with the backlight row in it, which is the one
 * this number has to hold: 2418 bytes before the clock block below and 2966
 * with it, against a 3072 that had never been checked against either.
 *
 * 106 bytes of headroom is not headroom. Four of the values in this document
 * are runtime strings - and a fifth, the `control` row, is a whole row that
 * is present only in an image whose set composed a transport, worth at most
 * another 182 bytes - and the longest of them is the SSID, which is up to 32
 * characters and is JSON-escaped on the way in, so a network named with a
 * quote in it can be four times its own length here. The margin this sheet
 * actually had was closer to fifteen bytes, and what is on the other side of
 * it is not a short sheet: snprintf truncates mid-key, lumilang refuses a
 * document that does not parse, and DEV-9 correctly leaves the app on the
 * glass - so the panel has a settings sheet that does nothing when you pull
 * it down, on one network and not on another. Hence the size, and hence the
 * check at the end of build(): the failure is cheap to state and expensive to
 * find. Heap (plug_doc_alloc()) only while built and rendered. @req CAP-5 */
#define VIEW_MAX 4736
static char *s_view;
static lv_obj_t *s_sheet;
static bool s_light = true;

/* The app screen this sheet is standing on, hidden for as long as it stands
 * there, and NULL when nothing is hidden. @req UI-22
 *
 * The pointer is kept rather than re-derived because the screen that has to
 * be put back is the one that was taken away: lumilang.c replaces the active
 * screen with a new object and deletes the old one, so `lv_screen_active()`
 * at close time is not reliably the same object it was at open time. It is
 * cleared from a delete callback rather than validated on use, which is the
 * pattern ui_clock.c already uses for the same hazard - a screen that goes
 * away under an open sheet must not leave a pointer here to un-hide. */
static lv_obj_t *s_covered;
/* The children of that screen this file hid, so that only those are put back.
 * Bounded, because an unbounded record here would be a heap allocation on the
 * path DEV-9 exists to keep working; cover_app() says what the bound buys. */
#define COVER_MAX 8
static lv_obj_t *s_hidden[COVER_MAX];
static uint8_t   s_hidden_n;

/* Set when this sheet handed the whole screen to one of the panel's own
 * screens - today only the provisioning one. The set is still the active
 * plugin as far as plug.c is concerned, so without this the runtime believes
 * the home app is on the glass and answers a back gesture with "already home"
 * while a completely different screen is showing. That is the specific kind of
 * lie DEV-9 is about: not a blank panel, but a panel saying something true of
 * a state it is no longer in. */
static bool s_handed_off;

/* Only the panel's own verbs, and they are all prefixed. `sys.` is reserved
 * for the runtime across the whole system - a plugin document that emits one
 * is refused by plugin/test/test_boundaries.py - which is what lets main.c
 * decide where an emit goes by looking at the verb rather than by tracking
 * which of two renderers produced it. */
#define V_CLOSE   "sys.close"
#define V_HOME    "sys.home"
/* Home, because a document may claim the back and home swipes: a row, so it
 * fits the narrowest sheet. @req UI-53 */
#define HOME_ROW \
    "{\"type\":\"button\",\"id\":\"set_home\",\"width\":\"fill\",\"height\":\"7mm\"," \
    "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_HOME "\"}}," \
    "\"children\":[{\"type\":\"label\",\"text\":\"" LV_SYMBOL_HOME "  Home\"," \
    "\"class\":\"v\"}]},"
#define V_WIFI    "sys.wifi"
#define V_LIGHT   "sys.light"
#define V_RESTART "sys.restart"
#define V_NAV     "sys.nav"
#define V_OTA     "sys.ota_check"
#define V_ORIENT  "sys.orient"
#define V_FPS     "sys.fps"

/* "on"/"off", named rather than a ternary inline in build() - that function
 * is already at complexcheck's own ceiling, and a branch belongs to the
 * function it is written in whichever form it takes. One mapping, used
 * here for the backlight row and by append_fps_row() below, rather than
 * two sites independently deciding what a bool prints as. */
static const char *onoff(bool v)
{
    return v ? "on" : "off";
}

/* Same row idiom as Navigation above. A debug tool, not a product setting -
 * a small chart of the panel's own FPS, off by default and costing nothing
 * while off (fps_overlay.c). Its own function rather than inline in
 * build(), which is already at complexcheck's own length ceiling. @req
 * UI-33 */
static int append_fps_row(int n)
{
    return n + snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"button\",\"id\":\"set_fps\",\"width\":\"fill\",\"height\":\"7mm\","
        "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_FPS "\"}},"
        "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"FPS chart\",\"class\":\"v\"},"
        "{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_fpsv\",\"text\":\"%s\","
        "\"class\":\"k\"}]}]},",
        onoff(fps_overlay_enabled()));
}

static void build(void)
{
    /* @req UI-18. Read once, like everything else this sheet shows - the
     * capability is a property of the board and does not change between
     * one open of the sheet and the next. */
    panel_config_t cfg;
    panel_config_load(&cfg);
    bool orient_live = panel_orient_live_capable(&cfg);

    char ssid[33] = "";
    bool up = panel_wifi_is_connected();
    if (up) {
        panel_wifi_ssid(ssid, sizeof(ssid));
    }
    /* Say what is true, including when what is true is "this board cannot".
     * A settings screen showing a brightness slider that moves nothing is
     * worse than one that says the board has no dimming. */
    const char *net = up ? ssid
                         : (panel_wifi_have_creds() ? "not connected"
                                                    : "no network set up");

    /* The origin, shortened to what identifies it. The scheme is the same on
     * every panel and the path is longer than the glass; what a person needs
     * to see is which host this panel is following. */
    char origin[64] = "";
    const char *o = panel_store_origin();
    if (!strncmp(o, "https://", 8)) {
        o += 8;
    } else if (!strncmp(o, "http://", 7)) {
        o += 7;
    }
    snprintf(origin, sizeof(origin), "%s", o);
    if (strlen(origin) > 30) {
        /* Truncate in the middle: the host is at the front and whatever
         * distinguishes two channels is usually at the end, so cutting either
         * end alone loses the half that answers the question. */
        memmove(origin + 14, "...", 3);
        memmove(origin + 17, o + strlen(o) - 13, 14);
    }

    const esp_app_desc_t *d = esp_app_get_description();
    const char *ver = d && d->version[0] ? d->version : "?";
    /* `held` beside the version while the watch is holding: a hand build
     * that the store will not replace, or a hold set from the console. It is
     * the one word that tells a person looking at a panel why the version
     * here is not the one the page publishes. @req OTA-5 */
    char verline[48];
    snprintf(verline, sizeof(verline), "%s%s", ver,
             panel_ota_held() ? " held" : "");

    /* When this board last actually asked the update page, in the same
     * s/min/h/d shape the uptime line below already uses - a plain elapsed
     * time off esp_timer_get_time(), computed fresh here rather than kept
     * running, because that is what "when did we last check" is: one answer
     * that every check (found something or not, reached the page or not)
     * updates, not a one-shot wait for an external event. See panel_ota.c. */
    char checked[24];
    if (panel_ota_in_progress()) {
        snprintf(checked, sizeof(checked), "checking...");
    } else {
        int64_t since = panel_ota_seconds_since_check();
        if (since < 0) {
            snprintf(checked, sizeof(checked), "never");
        } else if (since < 90) {
            snprintf(checked, sizeof(checked), "%d s ago", (int) since);
        } else if (since < 60 * 90) {
            snprintf(checked, sizeof(checked), "%d min ago", (int) (since / 60));
        } else if (since < 48 * 3600) {
            snprintf(checked, sizeof(checked), "%d h ago", (int) (since / 3600));
        } else {
            snprintf(checked, sizeof(checked), "%d d ago", (int) (since / 86400));
        }
    }

    /* The clock, and whether anything set it.
     *
     * This is here as a diagnostic and not because a settings sheet wants a
     * clock on it.
     *
     * Not, it turns out, because a wrong clock breaks TLS. It was written
     * believing that, and a booted panel then fetched the store over real
     * HTTPS with its clock at exactly 1970: CONFIG_MBEDTLS_HAVE_TIME_DATE is
     * unset, as it is by default in ESP-IDF and as nothing in our sdkconfig
     * fragments changes, so X.509 validity dates are never checked on this
     * build at all. The chain no clock -> certificate not yet valid -> store
     * unreachable is not a failure mode this firmware has, and anyone who
     * reads this row as evidence for it will lose a day. It is recorded here
     * because that day has already been spent once.
     *
     * What the row is still for: everything that reads wall-clock time is
     * downstream of one answer - the clock plugin first among them, through
     * the `time` capability - and this is where a person standing at the
     * glass can see what that answer currently is.
     *
     * When this row was written the interesting case was `no answer` on a
     * board that plainly had a network, because SNTP was started from the
     * Wi-Fi association callback rather than from having a route, so the
     * answer said as much about which kind of link the board had as about the
     * network. That is fixed: the request now goes out at boot on every board
     * (panel/main/panel_time.c). The row survived the fix because the states
     * it reports are still the states, and there are three of them now rather
     * than two.
     *
     * The actual time, not a tick. `01 Jan 1970 00:04` explains itself to
     * somebody standing in front of the glass in a way "not synced" does not,
     * and one format is used for both cases deliberately: a person reads the
     * year and knows, where two formats would be a second thing to trust.
     *
     * Read once, when the sheet is built, like every other row here - see the
     * header. No timer, and the minute rather than the second is the same
     * decision: this is an always-on wall panel, an ambient redraw carries
     * UI-13's policy with it, and on a reflective panel a ticking clock in a
     * sheet nobody has open is a full refresh a second for nobody. The sheet
     * is opened, read and closed, and reopening it is the refresh. */
    /* panel_time_clock() and not panel_time_now(), and this is the one
     * caller in the tree that wants the difference: the row shows the board's
     * reading whether or not it means anything, because `01 Jan 1970 00:04`
     * is the diagnostic. Everything that means the *time* uses the other
     * one. */
    time_t now = panel_time_clock();
    struct tm tm;
    localtime_r(&now, &tm);
    char when[32];
    strftime(when, sizeof(when), "%d %b %Y   %H:%M", &tm);

    /* This row used to run `tm.tm_year >= 120` itself, with a comment saying
     * it had to stay the same test ui_lock.c and ui_clock.c decide their
     * `--:--` on "or the panel would have two opinions about whether it knows
     * the time" - a rule held in a comment across three files.
     *
     * The same comment said what it wanted instead: "asking the SNTP client
     * directly would be the better question - it knows the difference between
     * never asked, asked and waiting, and answered - and there is no way to
     * put it from here that the host tier can also answer". There is now.
     * panel_time.c records what the SNTP client reports through the sync
     * callback that plugin/host/shim/esp_netif_sntp.h already declares, so
     * the question is asked in a form both tiers answer and panel/main still
     * does not know which tier it was compiled for. */
    panel_time_state_t tstate = panel_time_state();

    /* How long this board has been up, which is what makes the line above
     * mean something. Synced, it bounds when the answer came: a panel up four
     * minutes with a good clock got its time inside those four minutes.
     * Unsynced, it is the fault's age - "no answer in 3 d" is a panel that is
     * never going to get one, and "no answer in 8 s" is a panel that has not
     * finished booting, and those want opposite reactions from whoever is
     * standing there.
     *
     * The sync instant itself is not recoverable after the fact. The clock is
     * stepped rather than slewed, so nothing on the board remembers the
     * uptime at which it jumped, and deriving it from the offset gives the
     * wall time of the boot and not of the step. */
    int64_t up_s = esp_timer_get_time() / 1000000;
    char uptime[16];
    if (up_s < 90) {
        snprintf(uptime, sizeof(uptime), "%d s", (int) up_s);
    } else if (up_s < 60 * 90) {
        snprintf(uptime, sizeof(uptime), "%d min", (int) (up_s / 60));
    } else if (up_s < 48 * 3600) {
        snprintf(uptime, sizeof(uptime), "%d h", (int) (up_s / 3600));
    } else {
        snprintf(uptime, sizeof(uptime), "%d d", (int) (up_s / 86400));
    }

    /* Three states, three sentences. `no answer in 3 d` and `nothing asked
     * in 3 d` are different faults with different owners - one is a network
     * with no route out, the other is an image whose clock was never
     * published - and folding them into one line was the loss the boolean
     * caused. */
    char sntp[40];
    const char *shape = tstate == PANEL_TIME_SYNCED  ? "answered, up %s"
                      : tstate == PANEL_TIME_WAITING ? "no answer in %s"
                                                     : "nothing asked, up %s";
    snprintf(sntp, sizeof(sntp), shape, uptime);


#if PANEL_SIM
    const char *light = "none on this board";
#else
    const char *light = onoff(s_light);
#endif

    /* Laid out against the smallest panel this project ships (TOUCH.md rule
     * 15: the base case is the smallest panel). Every row is 7 mm, which is
     * the floor rather than the comfortable size, because the alternative on a
     * 320x240 panel is a sheet whose restart button is below the glass - which
     * is what the first version of this did. Rule 17's test applies and passes:
     * these are rare controls, and the function would otherwise not fit. */
    int n = 0;
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"lumilang\":1,\"id\":\"settings\","
        "\"classes\":{"
        "\"h\":{\"font\":\"title\",\"color\":\"fg\"},"
        "\"k\":{\"font\":\"label\",\"color\":\"muted\"},"
        "\"v\":{\"font\":\"label\",\"color\":\"fg\"},"
        "\"row\":{\"background_color\":\"surface_1\",\"border_radius\":\"1mm\",\"padding\":4},"
        "\"info\":{\"background_color\":\"surface_1\",\"border_radius\":\"1mm\",\"padding\":2},"
        /* `on_accent`, not `background_color`: the token the theme *derives* to be legible
         * on the accent, rather than the ground a page is painted on. `background_color`
         * measured Lc 66.6 here against a floor of 75.
         *
         * And Restart is `fg` on a surface with a `danger` *outline*, rather
         * than `warn` text. Four of the sixteen tokens exist to be read - fg,
         * muted, on_accent, on_accent_container - and the model states a
         * floor for each of them against each ground. The other twelve are
         * marks, and a mark held up as body text is held to the body role's
         * 75 wherever it is put: `warn` on a surface measured Lc 71, and
         * moving it to the page ground only reached 72. `fg/surface_1` is the
         * pair the theme derives for exactly this and is never below Lc 86 in
         * any direction, mode or display class. A border carries no text, so
         * `danger` says "this one reboots the board" where a mark is allowed
         * to speak - and TOUCH.md rule 8's real defence here was always the
         * distance, not the colour. Nothing below moves a floor; the floors
         * and the tokens are right and these styles were naming pairs that
         * were never graded until `hearth` landed the check. UI-11. */
        "\"go\":{\"background_color\":\"accent\",\"border_radius\":\"1mm\",\"color\":\"on_accent\"},"
        "\"warn\":{\"background_color\":\"surface_1\",\"border_radius\":\"1mm\",\"color\":\"fg\","
        "\"border_color\":\"danger\",\"border_width\":\"0.4mm\"}},"
        /* The one scrolling view in this application, and the sheet is the
         * right place for it: it is the screen that grows as a board gains
         * things worth setting, and it is already at the four comfortable
         * controls a 2.4" panel has room for. Without this, a fifth row is a
         * row nobody can reach.
         *
         * It needs an id because lumilang.c keeps a scrolling view's position by
         * id across a re-render, and this sheet re-renders on every choice
         * made in it - a row that scrolled back to the top each time somebody
         * changed the navigation mode would be a row you cannot use twice.
         *
         * What it costs is a stroke: a press that travels 2 mm on this sheet
         * is a scroll and not a tap, which is `SCROLL_LIMIT_MM` in lumilang.c
         * and the third layer of the stroke precedence in lumilang/TOUCH.md.
         * @req UI-5 */
        "\"root\":{\"type\":\"col\",\"id\":\"set_sheet\",\"width\":\"fill\","
        /* Millimetres, not device pixels (`pad: 3` is 0.5 mm on the bench,
         * 0.17 mm on the 1.43" round); these give the old 150 dpi counts. */
        "\"height\":\"fill\",\"padding\":\"0.5mm\",\"scroll\":\"y\","
        "\"gap\":\"2mm\",\"children\":[");

    /* Title, and the way out. Rule 18: the sheet draws a visible control that
     * leaves it. The gesture that opened it is a shortcut, never the only
     * route - see rule 5, which is why this button exists at all. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\",\"gap\":\"1mm\","
        "\"children\":["
        "{\"type\":\"label\",\"id\":\"set_title\",\"text\":\"Device\",\"class\":\"h\"},"
        "{\"type\":\"spacer\"},"
        "{\"type\":\"button\",\"id\":\"set_close\",\"width\":\"12mm\",\"height\":\"7mm\","
        "\"class\":\"go\",\"text\":\"" LV_SYMBOL_UP "\","
        "\"on\":{\"tap\":{\"emit\":\"" V_CLOSE "\"}}}]},");

    n += snprintf(s_view + n, VIEW_MAX - n, HOME_ROW
        "{\"type\":\"button\",\"id\":\"set_wifi\",\"width\":\"fill\",\"height\":\"7mm\","
        "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_WIFI "\"}},"
        "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"Wi-Fi\",\"class\":\"v\"},"
        "{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_net\",\"text\":\"%s\",\"class\":\"k\"}]}]},",
        net);

    /* Directly under the Wi-Fi row, and there are two lines here rather than
     * three because of what that row already says.
     *
     * "No time" and "no network" are different faults with the same symptom,
     * so a person reading this has to be able to tell them apart - which is
     * the third thing this block was going to state, until it turned out to
     * be stated 50 px above it. `set_net` is the Wi-Fi row's value and it is
     * already the SSID, "not connected" or "no network set up", read from the
     * same `panel_wifi_is_connected()` that panel_wifi.c sets on
     * IP_EVENT_STA_GOT_IP and clears on disconnect. That is a station with an
     * address, which is exactly the question. Saying it twice on a sheet with
     * room for four comfortable controls would cost a row to tell somebody
     * something they can already see, so the three facts are three
     * consecutive lines - network, time, whether anything set it - and only
     * two of them are new.
     *
     * Text and not controls, in the same `info` shape the image block at the
     * bottom of this sheet uses. It adds no touch target to a sheet already
     * at its budget (TOUCH.md rule 1), and nothing here is tappable because
     * there is nothing to do about it from here: the row above is where a
     * network gets fixed, and SNTP either answers or does not.
     *
     * No escaping, unlike the SSID in that row. Both of these are built here
     * from a fixed format and a bounded set of words - strftime in the C
     * locale, an integer, and one of two literals - so no quote can reach the
     * document. The SSID is escaped because it is whatever a router
     * broadcast; these are not. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"col\",\"width\":\"fill\",\"class\":\"info\",\"gap\":\"0.3mm\","
        "\"children\":["
        "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"time\",\"class\":\"k\"},{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_time\",\"text\":\"%s\",\"class\":\"v\"}]},"
        "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"sntp\",\"class\":\"k\"},{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_sntp\",\"text\":\"%s\",\"class\":\"v\"}]}]},",
        when, sntp);

    /* How the person gets around: swipe from the edges, a bar of buttons, or
     * a tab at the bottom edge (navbar.h). One row that cycles, because three
     * radio rows would push the restart button below the glass on the 2.4"
     * board - the same budget argument the backlight row makes below. The
     * choice is stored apart from the panel configuration so a re-probe cannot
     * lose it (panel_pref_nav_store). */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"button\",\"id\":\"set_nav\",\"width\":\"fill\",\"height\":\"7mm\","
        "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_NAV "\"}},"
        "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"Navigation\",\"class\":\"v\"},"
        "{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_navv\",\"text\":\"%s\","
        "\"class\":\"k\"}]}]},",
        navbar_mode_name(navbar_mode()));
    n = append_fps_row(n); /* @req UI-33 */
    /* Same row idiom as Navigation above - a button, value on the right,
     * applied at once and the row redrawn to say so. @req UI-18
     *
     * Present only where panel_orient_live_capable() says yes. Not
     * greyed-out on a board that cannot: a control that appears and then
     * does nothing is worse than one that was never there, and the absence
     * is itself the honest answer on this board's hardware rather than a
     * gap to explain.
     *
     * "Rotate", not a degree: each tap advances one quarter turn through
     * all four states and returns to the start on the fourth, and while
     * that is always a genuine rotation (never a mirror reflection - see
     * V_ORIENT below for the arithmetic that guarantees it), which of the
     * two swap_xy states is clockwise and which is counterclockwise is a
     * controller-specific MADCTL fact this project has no second board to
     * confirm (panel.h). Naming a degree here would be a claim this row
     * cannot back up; a live, restartless change makes a wrong guess about
     * direction cheap to correct - tap again. */
    if (orient_live) {
        n += snprintf(s_view + n, VIEW_MAX - n,
            "{\"type\":\"button\",\"id\":\"set_orient\",\"width\":\"fill\",\"height\":\"7mm\","
            "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_ORIENT "\"}},"
            "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\","
            "\"gap\":\"1mm\",\"children\":["
            "{\"type\":\"label\",\"text\":\"Rotate\",\"class\":\"v\"},"
            "{\"type\":\"spacer\"},"
            "{\"type\":\"label\",\"id\":\"set_orientv\","
            "\"text\":\"tap to turn\",\"class\":\"k\"}]}]},");
    }

    /* Same idiom as Wi-Fi and Navigation above: a row that is a button,
     * value on the right. The tap starts an asynchronous check - the row
     * cannot claim it finished before it has, which is why this reflects
     * panel_ota_in_progress() and panel_ota_seconds_since_check() rather than
     * a state this file keeps of its own. @req OTA-3 */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"button\",\"id\":\"set_ota\",\"width\":\"fill\",\"height\":\"7mm\","
        "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_OTA "\"}},"
        "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"Check for updates\",\"class\":\"v\"},"
        "{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_otav\",\"text\":\"%s\","
        "\"class\":\"k\"}]}]},",
        checked);

#if !PANEL_SIM
    /* A control only where there is something to control. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"button\",\"id\":\"set_light\",\"width\":\"fill\",\"height\":\"7mm\","
        "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_LIGHT "\"}},"
        "\"children\":[{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"Backlight\",\"class\":\"v\"},"
        "{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_lightv\",\"text\":\"%s\","
        "\"class\":\"k\"}]}]},",
        light);
#endif

    /* What this image is, and what the board can do. PLG-5 put the set
     * identifier in the version string so a panel can say what it is running
     * without being asked; this is where a person standing in front of one
     * reads it.
     *
     * The backlight appears here rather than as a row of its own on a board
     * that cannot dim - which the emulated panel cannot, having no backlight
     * pin at all. That is not a saving of space, it is the honest shape: a
     * button that does nothing when pressed is worse than a line of text
     * saying there is nothing to press. It also keeps this sheet inside the
     * four comfortable controls a 2.4" panel has room for, which is TOUCH.md
     * rule 1's corollary rather than a coincidence. */
    /* Where the way in has got to, when this image has a way in at all.
     *
     * A whole row rather than a value, because the row itself is the honest
     * part: an image composed with no transport plugin has no link to report,
     * and a `control` line reading `-` would be a fact invented for the sake
     * of a fixed layout. ctrl_link_state() answers NULL for that case and the
     * row is simply not built.
     *
     * This is the state a transport used to write onto the console strip with
     * cap_control_note(), which drew it over whatever app was showing for as
     * long as the link was down - and a board that cannot reach what it dials
     * is exactly the board that shows it longest. NET-3 puts the strip there for
     * what is being done to a network *through* this panel; where the panel's
     * own transport has got to is read here instead, which is where somebody
     * asking the question already is. The strip still carries the control
     * lines that arrive over that transport, which is the half of it the
     * requirement is actually about. @req NET-3
     *
     * Read once, at build time, like every other row on this sheet - the
     * header says why, and a link that comes up while the sheet is open is
     * one more reason to close it and pull it down again rather than one more
     * timer on an always-on panel.
     *
     * Not escaped, and it does not need to be: cap_control_link_set() reduces
     * whatever a plugin formatted to printable ASCII without a quote or a
     * backslash in it, precisely because this is the one value on this sheet
     * whose bytes come from a composed set rather than from this file. */
    const char *link = ctrl_link_state();

    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"col\",\"width\":\"fill\",\"class\":\"info\",\"gap\":\"0.3mm\",\"children\":["
        "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"image\",\"class\":\"k\"},{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_ver\",\"text\":\"%s\",\"class\":\"v\"}]},"
        /* The set id, in a place somebody diagnosing a panel will look for
         * it. It used to be the home screen's title - a hash shown to a
         * person who had not asked a question - and this is where the
         * question gets asked. Nothing about the id itself changes: PLG-5
         * still carries it in the version string above, mkstore.py still
         * matches channels on it and panel_ota.c still compares it - this is
         * the same figure, in the one place a person can read it back.
         * @req PLG-5 */
        "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"set\",\"class\":\"k\"},{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_setid\",\"text\":\"%s\",\"class\":\"v\"}]},"
        "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"store\",\"class\":\"k\"},{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_store\",\"text\":\"%s\",\"class\":\"v\"}]},",
        verline, g_plug_set_id, origin);

    /* Beside `store` because they are the same question asked in the two
     * directions - where this panel fetches from, and how it is reached - and
     * below every control on the sheet rather than up beside Wi-Fi, so a row
     * that only some compositions carry can never push a button a person needs
     * off the bottom of a 2.4" panel.
     *
     * A guarded append of the row's own literal, the way `set_orient` and the
     * OTA row above are written - not a `%s` in the enclosing literal fed a
     * pre-formatted buffer. That distinction is not style: glyphcheck.py
     * reconstructs this document by concatenating these literals in source
     * order and parsing the result, and a `%s` standing in for a whole object
     * reconstructs as a bare `X` between two rows, which is not JSON. The
     * check then refuses - it cannot grade what it cannot read - and no row on
     * this sheet gets its glyphs checked at all. Written this way the row is
     * part of the document the check parses, so `control` is graded against
     * the face that draws it like every other key on the sheet. */
    if (link) {
        n += snprintf(s_view + n, VIEW_MAX - n,
            "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"1mm\",\"children\":["
            "{\"type\":\"label\",\"text\":\"control\",\"class\":\"k\"},"
            "{\"type\":\"spacer\"},"
            "{\"type\":\"label\",\"id\":\"set_link\",\"text\":\"%s\",\"class\":\"v\"}]},",
            link);
    }

    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"row\",\"width\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"light\",\"class\":\"k\"},{\"type\":\"spacer\"},"
        "{\"type\":\"label\",\"id\":\"set_lightv\",\"text\":\"%s\",\"class\":\"v\"}]}]},",
        light);

    /* Restart is the only destructive thing here, so it sits at the far end of
     * the sheet from the rows people actually touch - TOUCH.md rule 8,
     * distance as the cheap defence. Not a confirmation, because a restart is
     * recoverable: the panel comes back. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"type\":\"button\",\"id\":\"set_restart\",\"width\":\"fill\",\"height\":\"7mm\","
        "\"class\":\"warn\",\"text\":\"Restart\","
        "\"on\":{\"tap\":{\"emit\":\"" V_RESTART "\"}}}");

    n += snprintf(s_view + n, VIEW_MAX - n, "]}}");

    /* snprintf reports what it *would* have written, so this is the one place
     * that can tell a full document from a truncated one - after which the
     * evidence is gone and all anybody has is JSON that stops mid-key. Worth
     * a line because the failure it names is invisible: lumilang_render_into()
     * below would refuse the document, DEV-9 would correctly leave the app on
     * the glass, and the panel would have a settings sheet that does nothing
     * when you pull it down. Not a truncation guard - the buffer is sized for
     * the sheet - a statement of which of the two failures happened. */
    if (n >= VIEW_MAX) {
        ESP_LOGE(TAG, "the settings sheet needs %d bytes and VIEW_MAX is %d - "
                      "what follows is a truncated document and it will not "
                      "parse", n + 1, VIEW_MAX);
    }
}

/* ------------------------------------------------- the app underneath -----
 *
 * @req UI-22
 *
 * Why the app is hidden rather than left alone, when the sheet is opaque and
 * covers all of it: LVGL's occlusion optimisation does not apply here.
 * `refr_configured_layer()` asks `lv_refr_get_top_obj()` which object fully
 * covers an invalid area, and it asks it about the ACTIVE SCREEN only; the
 * top and sys layers are then drawn with the comment "Also refresh top and
 * sys layer unconditionally". This sheet is on the top layer. So the app
 * beneath it was rendered for every invalid area of every frame, however
 * opaque the sheet - and the sheet is the one scrolling view in this
 * application, which means the whole viewport is dirty on every scroll frame,
 * twice, into PSRAM draw buffers, flushed in bounced chunks. Opacity was
 * buying a correct picture and never a skipped draw. Read in LVGL v9.4.0's
 * `src/core/lv_refr.c`; the report is `research/settings-scroll.md`.
 *
 * Hiding is what turns that off, and it turns off more than the draw.
 * `lv_obj_area_is_visible()` refuses an invalidation whose object or any
 * parent is hidden, so an app that repaints under an open sheet - the clock's
 * twice-a-second tick, above all - no longer even marks the display dirty,
 * and the refresh that used to follow does not happen. `lv_obj_refr()` checks
 * the flag before it draws anything, so the app's whole tree is skipped.
 *
 * THE SCREEN'S CHILDREN, AND NOT THE SCREEN, and this is not a style
 * preference - it is a crash. `lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN)`
 * in LVGL v9.4.0 ends with
 *
 *     lv_obj_invalidate(obj);
 *     lv_obj_mark_layout_as_dirty(lv_obj_get_parent(obj));
 *     lv_obj_mark_layout_as_dirty(obj);
 *
 * unconditionally, and `lv_obj_mark_layout_as_dirty()` opens with a bare
 * `obj->layout_inv = 1`. A screen has no parent, so un-hiding one dereferences
 * NULL. `lv_obj_add_flag()` reaches the same pair only behind
 * `was_on_layout != lv_obj_is_layout_positioned(obj)`, which is false either
 * way for a parentless object - so hiding a screen works and un-hiding it
 * segfaults, and a change that only ever hid one would look correct. This one
 * did: it took a SIGSEGV in `close-sheet` under
 * `plugin/host/scenarios/pool-worst-case.yml` to find, on 2026-09-06, with
 * every framebuffer digest and the whole lvglcmp suite green either side of
 * it, because neither of those ever closes a sheet.
 *
 * Fixed upstream in v9.6.0 (lvgl/lvgl#10104) - checked directly, no longer
 * segfaults. Kept as a design choice now, not a forced one.
 *
 * So every object this file passes to `lv_obj_remove_flag()` has a parent, by
 * construction. What is left drawn is the screen's own background - one
 * rectangle, against the app's whole tree - because `lv_refr_get_top_obj()`
 * still finds the screen opaque and covering once its children are gone.
 * Measured at the host tier: see the two `sheet-scroll-*` scenarios.
 *
 * What was NOT done, and why. Moving the sheet onto the active screen is the
 * shorter fix and it is wrong: lumilang.c builds a new screen object and deletes
 * the old one on every full re-render, so a sheet parented to the screen dies
 * with it. That is precisely what "it survives lv_screen_load()" at the top
 * of this file is worth, and this change keeps it - the sheet does not move.
 * Neither does anything else about the layering: the navbar is on the top
 * layer above the sheet and still is, panel_gesture.c walks the screen and
 * the top layer separately and still finds both, and ctrl_channel.c's
 * SCROLL/SCROLLTO look the id up on the screen and then on the top layer and
 * still find it where they always did.
 *
 * One behaviour does change, and it is a fix rather than a cost. This sheet
 * is deliberately not clickable (see ui_settings_show()), and LVGL's hit
 * search walks the sys layer, then the top layer, then the active screen - so
 * a press landing on the sheet's padding, where nothing on the top layer
 * answers, used to fall through to whatever app widget was underneath. A
 * hidden object is skipped by `lv_indev_search_obj()`, so it cannot any more.
 * Nobody could have been aiming at that widget: it was not on the glass.
 *
 * The bound exists so that this can never be the thing that fails. A screen
 * with more direct children than the record holds is left alone and draws as
 * it always did - a panel that is slower than it could be, rather than a
 * panel with a settings sheet that is not safe to close. Every screen this
 * renderer builds has exactly one: lumilang.c's build_screen() renders a single
 * root into it. */
static void covered_gone(lv_event_t *e)
{
    (void) e;
    /* The screen took its children with it, so there is nothing left to put
     * back and nothing here still points at anything. */
    s_covered = NULL;
    s_hidden_n = 0;
}

static void uncover_app(void)
{
    for (uint8_t i = 0; i < s_hidden_n; i++) {
        lv_obj_remove_flag(s_hidden[i], LV_OBJ_FLAG_HIDDEN);
    }
    s_hidden_n = 0;
    if (s_covered) {
        lv_obj_remove_event_cb(s_covered, covered_gone);
        s_covered = NULL;
    }
}

static void cover_app(void)
{
    lv_obj_t *scr = lv_screen_active();
    if (!scr || scr == s_covered) {
        return;
    }
    uncover_app();
    uint32_t n = lv_obj_get_child_count(scr);
    if (n > COVER_MAX) {
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *child = lv_obj_get_child(scr, (int32_t) i);
        /* Only what this file hid is what this file puts back. A child the
         * app hid for its own reasons stays hidden when the sheet closes. */
        if (lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        lv_obj_add_flag(child, LV_OBJ_FLAG_HIDDEN);
        s_hidden[s_hidden_n++] = child;
    }
    lv_obj_add_event_cb(scr, covered_gone, LV_EVENT_DELETE, NULL);
    s_covered = scr;
}

/* Called once per pass of the UI loop, and it is the reason the accept line
 * can say "while the sheet is up" rather than "when the sheet was opened".
 * @req UI-22
 *
 * ui_settings_show() covers the screen it found and ui_settings_hide()
 * uncovers it, which is the whole story for as long as the app underneath
 * keeps the same screen object. It does not always: lumilang.c falls back from
 * its patch path to a full rebuild whenever a `when` changes the shape of the
 * tree, and a rebuild is a new screen - visible, because nothing has hidden
 * it yet - so without this the app quietly starts drawing under the sheet
 * again and nothing says so. Two pointer comparisons per pass is a cheaper
 * way to hold an invariant than a reader's memory of which paths can swap a
 * screen. */
void ui_settings_service(void)
{
    if (!ui_settings_visible()) {
        uncover_app();
        return;
    }
    cover_app();
}

bool ui_settings_visible(void)
{
    return s_sheet && !lv_obj_has_flag(s_sheet, LV_OBJ_FLAG_HIDDEN);
}

bool ui_settings_handed_off(void)
{
    return s_handed_off;
}

void ui_settings_took_back(void)
{
    s_handed_off = false;
}

void ui_settings_hide(void)
{
    if (s_sheet) {
        lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_HIDDEN);
    }
    /* Here rather than only in the service pass, so the app is back on the
     * glass in the same frame the sheet leaves it - and so that the one caller
     * that hands the screen on (V_WIFI, below) un-hides before ui_wifi.c loads
     * a screen of its own. @req UI-22 */
    uncover_app();
}

/* Registered with lumilang.c (lumilang_register_evictable()) so a document that
 * is otherwise too big to fit the pool can reclaim this sheet's widgets
 * before the panel refuses it. Only acts while the sheet is hidden: visible
 * means it is what the user is looking at right now, and evicting that would
 * trade one DEV-9 failure (a blank instead of the last thing that worked) for
 * another. It is also, incidentally, why this is safe to call while the
 * sheet is rendering its own document - lumilang_render_into() has already
 * emptied the container before budget_check() can call this, so there is
 * nothing left for a hidden check to find even in that case; a currently
 * visible sheet is skipped regardless. lv_obj_clean() rather than
 * lv_obj_delete(): the container stays, so the next ui_settings_show() does
 * not have to redo the one-time setup below. */
static void evict_sheet(void)
{
    if (s_sheet && lv_obj_has_flag(s_sheet, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clean(s_sheet);
    }
}

void ui_settings_show(void)
{
    if (!s_sheet) {
        /* On the top layer, so an app repainting underneath cannot take it
         * away and closing it does not cost the app a re-render. */
        s_sheet = lv_obj_create(lv_layer_top());
        /* The ground of the sheet is structure, not a control. LVGL makes a
         * fresh object clickable, and a clickable container sitting in front
         * of the things it contains is the swallowing bug lumilang.c already had
         * to fix once - TOUCH.md rule 2, and uicheck reported this one on the
         * real screen before anybody hit it. It still covers the app beneath:
         * being opaque is what stops a press reaching through, and being
         * unclickable is what stops it eating one aimed at a row. */
        lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_border_width(s_sheet, 0, 0);
        lv_obj_set_style_radius(s_sheet, 0, 0);
        lv_obj_set_size(s_sheet, lv_pct(100), lv_pct(100));
        lv_obj_align(s_sheet, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_user_data(s_sheet, (void *) "sys_settings");
        lumilang_register_evictable("settings-sheet", evict_sheet);
    }

    s_view = plug_doc_alloc(VIEW_MAX);
    esp_err_t err = ESP_ERR_NO_MEM;
    lumilang_report_t rep;
    if (s_view) {
        build();
        err = lumilang_render_into(s_sheet, s_view, NULL, &rep);
    }
    plug_doc_done();
    s_view = NULL;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the settings sheet did not render (%s)",
                 esp_err_to_name(err));
        /* DEV-9: never leave a blank. If the sheet cannot be drawn, do not
         * put an empty black rectangle over the app - leave the app alone. */
        lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_HIDDEN);
        /* And the app is left visible, which is the whole of DEV-9 here: a
         * re-open that fails must not hide the screen a previous open hid.
         * @req UI-22 */
        uncover_app();
        return;
    }
    lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_sheet);
    navbar_raise();                         /* the bar stays above the sheet */
    /* After the render succeeded and not before it, so the failure path above
     * is reached with the app still on the glass. @req UI-22 */
    cover_app();
    printf("@@SETTINGS {\"open\":true}\n");
    fflush(stdout);
}

/* The verb dispatch itself, plus one thing no single verb owns: whether the
 * app underneath this sheet needs telling about what just happened.
 * `*refresh_app` starts false and only a verb that actually changed
 * something the app reads live (V_ORIENT, V_NAV - so far) sets it, which is
 * what lets `ui_settings_event()` below call `plug_refresh(NULL)` in exactly
 * one place rather than each such verb remembering to bolt its own call on,
 * the way V_ORIENT alone used to. A verb that only redraws this sheet
 * (V_CLOSE, V_WIFI, V_LIGHT, V_OTA, V_RESTART) never touches it, so it stays
 * false and costs nothing. @req UI-18 */
/* One quarter turn forward from whatever is on the glass now, computed from
 * the current live state rather than from a remembered starting point,
 * which is what makes this stateless: apply it four times and swap_xy,
 * mirror_x and mirror_y are all back where they started. The step is the
 * fixed transform that keeps every state a genuine rotation - never a
 * mirror reflection, which flipping the "wrong" one of the three bits would
 * produce instead: toggle swap_xy, and toggle exactly one mirror bit each
 * time, alternating which one. From (sx=0,mx=b,my=c) that visits
 * (1,b,!c) -> (0,!b,!c) -> (1,!b,c) -> (0,b,c), and the second stop is
 * always a true 180-degree point reflection of the first, regardless of
 * what b and c started as - the one fact this project can state about the
 * cycle with full confidence without a second board to check the other two
 * stops against (panel.h). Applied at once, live, for the same reason
 * V_NAV is below: a person sees what they chose while the sheet is still
 * open. No restart, because panel_orient_live_capable() is what decided
 * whether this row exists at all (build(), above); a tap only ever reaches
 * this handler on a board that already said yes. @req UI-18 */
/* @glass-hazard UI-18 prior:#302,#411,#413: rotation still reproduces on real glass after four prior "completed" attempts (plug_refresh(NULL), two source-level investigations, a shipped invalidate-calls fix later reverted as confirmed not to fix it) - every one green on host/QEMU, none resolving on the board. See REG-6; retag or remove once a fix is glass-confirmed. */
static void dispatch_verb_orient(bool *refresh_app)
{
    /* Asked of the live panel, not of storage. panel_config_load() would
     * answer this question wrongly and quietly on a board whose NVS read
     * fails: it fills in the compiled-in fallback board's triple and
     * returns an error, so a tap would turn a quarter from an orientation
     * this panel is not in, and then persist it. panel_orient_current()
     * either knows or says it does not. */
    bool sx, mx, my;
    if (!panel_orient_current(&sx, &mx, &my)) {
        ESP_LOGE(TAG, "cannot read the orientation on the glass, so "
                      "there is no next quarter turn to compute - "
                      "leaving the panel as it is");
        ui_settings_show();
        return;
    }
    bool new_sx = !sx;
    bool new_mx = sx ? !mx : mx;
    bool new_my = sx ? my  : !my;
    esp_err_t err = panel_orient_apply_live(new_sx, new_mx, new_my);
    if (err != ESP_OK) {
        /* Two different failures, and the log says which: refused outright
         * (nothing moved) or applied-but-not-stored (the glass turned and a
         * restart will undo it). panel_display.c has said which of the two
         * it was; this is the tap that caused it. */
        ESP_LOGE(TAG, "orientation change did not fully succeed (%s)",
                 esp_err_to_name(err));
    }
    /* The app underneath this sheet, not just the sheet itself, needs
     * telling - UI-22 keeps it undrawn while the sheet is up, but
     * "undrawn" is not "unchanged": it is a screen LVGL already resized in
     * panel_orient_apply_live() (lv_display_set_resolution() moves the
     * screen object and the layers, LV_EVENT_SIZE_CHANGED and all), built
     * from a document that was never told to lay out again. See
     * dispatch_verb()'s own header comment for how that "telling" is done,
     * and why in exactly one place.
     *
     * Asked of the live panel, not of `err`: `err` conflates a refusal that
     * moved nothing with a real apply whose *storage* failed afterwards
     * (panel_orient_apply_live()'s own comment above panel_config_store()
     * names both), and only the latter still owes the app a telling.
     * `panel_orient_current()` reads `s_cfg.swap_xy`, which is updated
     * unconditionally before storage is ever attempted - re-reading it
     * tells the two failures apart where `err` alone cannot. Compared on
     * `swap_xy` alone, not the full triple: it is the one bit a turn ever
     * moves LVGL's resolution over (`180° never needs it` - the need
     * section above), and `new_sx` is always `!sx` here, so this is "did
     * the glass reach the resolution-relevant half of the turn just
     * asked for". History and the regression this caught on the host
     * tier's stubbed mirror-bit tracking: `requirements/UI-18.md`,
     * 2026-09-10. @req UI-18 */
    bool cur_sx;
    *refresh_app = panel_orient_current(&cur_sx, NULL, NULL) &&
                   cur_sx == new_sx;
    ui_settings_show();                     /* redraw either way */
}

static bool dispatch_verb(const char *verb, bool *refresh_app)
{
    if (!verb) {
        return false;
    }
    if (!strcmp(verb, V_CLOSE)) {
        ui_settings_hide();
        return true;
    }
    if (!strcmp(verb, V_WIFI)) {
        /* The provisioning screen this application already has. It loads a
         * screen of its own, so the sheet comes off first - two things
         * claiming the glass is how ui_lock and ui_wifi ended up pointing at
         * deleted objects once already. */
        ui_settings_hide();
        s_handed_off = true;
        ui_wifi_show();
        return true;
    }
    if (!strcmp(verb, V_LIGHT)) {
#if PANEL_SIM
        /* Nothing to switch: the emulated panel has no backlight pin. Saying
         * so beats a control that appears to work. */
        ESP_LOGI(TAG, "no backlight on the bench");
#else
        s_light = !s_light;
        panel_display_backlight(s_light);
        ui_settings_show();                 /* redraw, so the row says the new state */
#endif
        return true;
    }
    if (!strcmp(verb, V_OTA)) {
        /* Same call ui_clock.c's own manual "check for updates" button makes
         * (panel_ota_start()) - one OTA path, asked from two screens. No
         * callback: this sheet has no progress bar, and reopening it (or the
         * `checking...` text this row already shows while
         * panel_ota_in_progress() is true) is the redraw. Unlike V_LIGHT and
         * V_NAV below, this does not call ui_settings_show() again
         * immediately after - a synchronous change is safe to claim finished
         * on the spot; a check that has only just been started is not. */
        ESP_LOGI(TAG, "checking for an update from the settings sheet");
        panel_ota_start(NULL);
        return true;
    }
    if (!strcmp(verb, V_ORIENT)) {
        dispatch_verb_orient(refresh_app);
        return true;
    }
    if (!strcmp(verb, V_NAV)) {
        /* gesture -> buttons -> edge -> gesture. Applied at once so the person
         * sees what they chose while the sheet is still open, and stored so it
         * survives the restart button two rows down. On a round panel the
         * buttons step is refused by navbar_apply and lands on edge, so the
         * cycle is two long there; the row says what was actually applied. */
        static const nav_mode_t next[] = { NAV_BUTTONS, NAV_EDGE, NAV_GESTURE };
        nav_mode_t m = next[navbar_mode()];
        navbar_apply(m, !strcmp(lumilang_shape(), "round"));
        panel_pref_nav_store(navbar_mode_name(navbar_mode()));
        /* navbar_apply() always calls lumilang_set_bar_inset() - unconditionally,
         * even on the round-panel redirect above - and that value is baked
         * into every document's pad_bottom at the next lumilang_render(), not
         * read live. The app underneath this sheet has the same staleness
         * UI-18's V_ORIENT above does, for the same reason: nothing here ever
         * told it. See dispatch_verb()'s header comment. */
        *refresh_app = true;
        ui_settings_show();                 /* redraw, so the row says the new state */
        return true;
    }
    if (!strcmp(verb, V_FPS)) {
        bool on = !fps_overlay_enabled();
        fps_overlay_set_enabled(on);
        panel_pref_fps_store(on);
        ui_settings_show();                 /* redraw, so the row says the new state */
        return true;
    }
    if (!strcmp(verb, V_RESTART)) {
        ESP_LOGW(TAG, "restarting from the settings sheet");
        esp_restart();
        return true;
    }
    return false;
}

bool ui_settings_event(const char *verb)
{
    bool refresh_app = false;
    bool handled = dispatch_verb(verb, &refresh_app);
    if (refresh_app) {
        plug_refresh(NULL);
    }
    return handled;
}
