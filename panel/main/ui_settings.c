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
 *    re-rendered and no plugin is stopped.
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

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "lvgl.h"

#include "lumilang.h"
#include "navbar.h"
#include "panel.h"
#include "plug.h"

static const char *TAG = "settings";

#define VIEW_MAX 3072
static char s_view[VIEW_MAX];
static lv_obj_t *s_sheet;
static bool s_light = true;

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
#define V_WIFI    "sys.wifi"
#define V_LIGHT   "sys.light"
#define V_RESTART "sys.restart"
#define V_NAV     "sys.nav"

static void build(void)
{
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

#if PANEL_SIM
    const char *light = "none on this board";
#else
    const char *light = s_light ? "on" : "off";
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
        /* The sheet is drawn over an app, on the top layer. The safe-area
         * inset exists to keep an *app* out of the gesture strips, and this is
         * not an app - so it takes the whole panel. */
        "\"bleed\":true,"
        "\"styles\":{"
        "\"h\":{\"font\":\"lg\",\"color\":\"fg\"},"
        "\"k\":{\"font\":\"sm\",\"color\":\"muted\"},"
        "\"v\":{\"font\":\"sm\",\"color\":\"fg\"},"
        "\"row\":{\"bg\":\"surface\",\"radius\":\"1mm\",\"pad\":4},"
        "\"info\":{\"bg\":\"surface\",\"radius\":\"1mm\",\"pad\":2},"
        /* `on_accent`, not `bg`: the token the theme *derives* to be legible
         * on the accent, rather than the ground a page is painted on. `bg`
         * measured Lc 66.6 here against a floor of 75.
         *
         * And Restart is `fg` on a surface with a `danger` *outline*, rather
         * than `warn` text. Four of the sixteen tokens exist to be read - fg,
         * muted, on_accent, on_accent_container - and the model states a
         * floor for each of them against each ground. The other twelve are
         * marks, and a mark held up as body text is held to the body role's
         * 75 wherever it is put: `warn` on a surface measured Lc 71, and
         * moving it to the page ground only reached 72. `fg/surface1` is the
         * pair the theme derives for exactly this and is never below Lc 86 in
         * any direction, mode or display class. A border carries no text, so
         * `danger` says "this one reboots the board" where a mark is allowed
         * to speak - and TOUCH.md rule 8's real defence here was always the
         * distance, not the colour. Nothing below moves a floor; the floors
         * and the tokens are right and these styles were naming pairs that
         * were never graded until `hearth` landed the check. UI-11. */
        "\"go\":{\"bg\":\"accent\",\"radius\":\"1mm\",\"color\":\"on_accent\"},"
        "\"warn\":{\"bg\":\"surface\",\"radius\":\"1mm\",\"color\":\"fg\","
        "\"border\":\"danger\",\"border_w\":\"0.4mm\"}},"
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
        "\"root\":{\"t\":\"col\",\"id\":\"set_sheet\",\"w\":\"fill\","
        /* Millimetres, for the reason every other measurement in this tree
         * is one: a bare number is device pixels, and `pad: 3` is 0.5 mm on
         * the bench and 0.17 mm on the 1.43" round - the same document laid
         * out to two different designs. The values below are the ones that
         * come out at the pixel counts this sheet already had at 150 dpi, so
         * nothing moves on the bench and everything scales off it. */
        "\"h\":\"fill\",\"pad\":\"0.5mm\",\"scroll\":\"y\","
        "\"gap\":\"2mm\",\"children\":[");

    /* Title, and the way out. Rule 18: the sheet draws a visible control that
     * leaves it. The gesture that opened it is a shortcut, never the only
     * route - see rule 5, which is why this button exists at all. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"row\",\"w\":\"fill\",\"align\":\"center\",\"gap\":\"1mm\","
        "\"children\":["
        "{\"t\":\"label\",\"id\":\"set_title\",\"text\":\"Device\",\"s\":\"h\"},"
        "{\"t\":\"spacer\"},"
        "{\"t\":\"button\",\"id\":\"set_close\",\"w\":\"12mm\",\"h\":\"7mm\","
        "\"s\":\"go\",\"text\":\"" LV_SYMBOL_UP "\","
        "\"on\":{\"tap\":{\"emit\":\"" V_CLOSE "\"}}}]},");

    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"button\",\"id\":\"set_wifi\",\"w\":\"fill\",\"h\":\"7mm\","
        "\"s\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_WIFI "\"}},"
        "\"children\":[{\"t\":\"row\",\"w\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"t\":\"label\",\"text\":\"Wi-Fi\",\"s\":\"v\"},"
        "{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_net\",\"text\":\"%s\",\"s\":\"k\"}]}]},",
        net);

    /* How the person gets around: swipe from the edges, a bar of buttons, or
     * a tab at the bottom edge (navbar.h). One row that cycles, because three
     * radio rows would push the restart button below the glass on the 2.4"
     * board - the same budget argument the backlight row makes below. The
     * choice is stored apart from the panel configuration so a re-probe cannot
     * lose it (panel_pref_nav_store). */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"button\",\"id\":\"set_nav\",\"w\":\"fill\",\"h\":\"7mm\","
        "\"s\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_NAV "\"}},"
        "\"children\":[{\"t\":\"row\",\"w\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"t\":\"label\",\"text\":\"Navigation\",\"s\":\"v\"},"
        "{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_navv\",\"text\":\"%s\","
        "\"s\":\"k\"}]}]},",
        navbar_mode_name(navbar_mode()));

#if !PANEL_SIM
    /* A control only where there is something to control. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"button\",\"id\":\"set_light\",\"w\":\"fill\",\"h\":\"7mm\","
        "\"s\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_LIGHT "\"}},"
        "\"children\":[{\"t\":\"row\",\"w\":\"fill\",\"align\":\"center\","
        "\"gap\":\"1mm\",\"children\":["
        "{\"t\":\"label\",\"text\":\"Backlight\",\"s\":\"v\"},"
        "{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_lightv\",\"text\":\"%s\","
        "\"s\":\"k\"}]}]},",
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
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"col\",\"w\":\"fill\",\"s\":\"info\",\"gap\":\"0.3mm\",\"children\":["
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"t\":\"label\",\"text\":\"image\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_ver\",\"text\":\"%s\",\"s\":\"v\"}]},"
        /* The set id, in a place somebody diagnosing a panel will look for
         * it. It used to be the home screen's title - a hash shown to a
         * person who had not asked a question - and this is where the
         * question gets asked. Nothing about the id itself changes: PLG-5
         * still carries it in the version string above, mkstore.py still
         * matches channels on it and panel_ota.c still compares it - this is
         * the same figure, in the one place a person can read it back.
         * @req PLG-5 */
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"t\":\"label\",\"text\":\"set\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_setid\",\"text\":\"%s\",\"s\":\"v\"}]},"
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"t\":\"label\",\"text\":\"store\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_store\",\"text\":\"%s\",\"s\":\"v\"}]},"
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":\"1mm\",\"children\":["
        "{\"t\":\"label\",\"text\":\"light\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_lightv\",\"text\":\"%s\",\"s\":\"v\"}]}]},",
        ver, g_plug_set_id, origin, light);

    /* Restart is the only destructive thing here, so it sits at the far end of
     * the sheet from the rows people actually touch - TOUCH.md rule 8,
     * distance as the cheap defence. Not a confirmation, because a restart is
     * recoverable: the panel comes back. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"button\",\"id\":\"set_restart\",\"w\":\"fill\",\"h\":\"7mm\","
        "\"s\":\"warn\",\"text\":\"Restart\","
        "\"on\":{\"tap\":{\"emit\":\"" V_RESTART "\"}}}");

    snprintf(s_view + n, VIEW_MAX - n, "]}}");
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
    }

    build();
    lumilang_report_t rep;
    esp_err_t err = lumilang_render_into(s_sheet, s_view, NULL, &rep);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the settings sheet did not render (%s)",
                 esp_err_to_name(err));
        /* DEV-9: never leave a blank. If the sheet cannot be drawn, do not
         * put an empty black rectangle over the app - leave the app alone. */
        lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_sheet);
    navbar_raise();                         /* the bar stays above the sheet */
    printf("@@SETTINGS {\"open\":true}\n");
    fflush(stdout);
}

bool ui_settings_event(const char *verb)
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
