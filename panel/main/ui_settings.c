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
#include "panel.h"
#include "plug.h"

static const char *TAG = "settings";

#define VIEW_MAX 2560
static char s_view[VIEW_MAX];
static lv_obj_t *s_sheet;
static bool s_light = true;

/* Only the panel's own verbs, and they are all prefixed. `sys.` is reserved
 * for the runtime across the whole system - a plugin document that emits one
 * is refused by plugin/test/test_boundaries.py - which is what lets main.c
 * decide where an emit goes by looking at the verb rather than by tracking
 * which of two renderers produced it. */
#define V_CLOSE   "sys.close"
#define V_WIFI    "sys.wifi"
#define V_LIGHT   "sys.light"
#define V_RESTART "sys.restart"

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

    char origin[96] = "";
    snprintf(origin, sizeof(origin), "%s", panel_store_origin());

    const esp_app_desc_t *d = esp_app_get_description();
    const char *ver = d && d->version[0] ? d->version : "?";

#if PANEL_SIM
    const char *light = "no backlight control on this board";
#else
    const char *light = s_light ? "on" : "off";
#endif

    int n = 0;
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"lumilang\":1,\"id\":\"settings\","
        /* The sheet is its own surface, drawn over whatever it covers, so it
         * bleeds to the panel edge on purpose: the safe-area inset exists to
         * keep an app out of the gesture strips, and this is not an app. */
        "\"bleed\":true,"
        "\"styles\":{"
        "\"h\":{\"font\":\"lg\",\"color\":\"fg\"},"
        "\"k\":{\"font\":\"sm\",\"color\":\"muted\"},"
        "\"v\":{\"font\":\"sm\",\"color\":\"fg\"},"
        "\"row\":{\"bg\":\"surface\",\"radius\":6,\"pad\":6},"
        "\"go\":{\"bg\":\"accent\",\"radius\":6,\"pad\":6,\"color\":\"bg\"},"
        "\"warn\":{\"bg\":\"surface\",\"radius\":6,\"pad\":6,\"color\":\"warn\"}},"
        "\"root\":{\"t\":\"col\",\"w\":\"fill\",\"h\":\"fill\",\"pad\":6,"
        "\"gap\":4,\"children\":[");

    /* Title, and the way out. Rule 18: the sheet draws a visible control that
     * leaves it. The gesture that opened it is a shortcut, never the only
     * route - see TOUCH.md rule 5, which is why this button is here at all. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"row\",\"w\":\"fill\",\"align\":\"center\",\"gap\":6,"
        "\"children\":["
        "{\"t\":\"label\",\"id\":\"set_title\",\"text\":\"Device\",\"s\":\"h\"},"
        "{\"t\":\"spacer\"},"
        "{\"t\":\"button\",\"id\":\"set_close\",\"w\":\"12mm\",\"h\":\"9mm\","
        "\"s\":\"go\",\"text\":\"" LV_SYMBOL_UP "\","
        "\"on\":{\"tap\":{\"emit\":\"" V_CLOSE "\"}}}]},");

    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"button\",\"id\":\"set_wifi\",\"w\":\"fill\",\"h\":\"9mm\","
        "\"s\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_WIFI "\"}},"
        "\"children\":[{\"t\":\"row\",\"w\":\"fill\",\"align\":\"center\","
        "\"gap\":6,\"children\":["
        "{\"t\":\"label\",\"text\":\"" LV_SYMBOL_WIFI "\",\"s\":\"k\"},"
        "{\"t\":\"label\",\"text\":\"Wi-Fi\",\"s\":\"v\"},"
        "{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_net\",\"text\":\"%s\",\"s\":\"k\"}]}]},",
        net);

    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"button\",\"id\":\"set_light\",\"w\":\"fill\",\"h\":\"9mm\","
        "\"s\":\"row\",\"on\":{\"tap\":{\"emit\":\"" V_LIGHT "\"}},"
        "\"children\":[{\"t\":\"row\",\"w\":\"fill\",\"align\":\"center\","
        "\"gap\":6,\"children\":["
        "{\"t\":\"label\",\"text\":\"" LV_SYMBOL_EYE_OPEN "\",\"s\":\"k\"},"
        "{\"t\":\"label\",\"text\":\"Backlight\",\"s\":\"v\"},"
        "{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_lightv\",\"text\":\"%s\",\"s\":\"k\"}]}]},",
        light);

    /* What this image is. PLG-5 put the set identifier in the version string
     * so a panel can say what it is running without being asked; this is where
     * a person standing in front of one reads it. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"col\",\"w\":\"fill\",\"s\":\"row\",\"gap\":2,\"children\":["
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":6,\"children\":["
        "{\"t\":\"label\",\"text\":\"set\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_set\",\"text\":\"%s\",\"s\":\"v\"}]},"
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":6,\"children\":["
        "{\"t\":\"label\",\"text\":\"image\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_ver\",\"text\":\"%s\",\"s\":\"v\"}]},"
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":6,\"children\":["
        "{\"t\":\"label\",\"text\":\"store\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_store\",\"text\":\"%s\",\"s\":\"v\"}]},"
        "{\"t\":\"row\",\"w\":\"fill\",\"gap\":6,\"children\":["
        "{\"t\":\"label\",\"text\":\"panel\",\"s\":\"k\"},{\"t\":\"spacer\"},"
        "{\"t\":\"label\",\"id\":\"set_dpi\",\"text\":\"%dx%d, %d dpi\","
        "\"s\":\"v\"}]}]},",
        g_plug_set_id, ver, origin,
        (int) lv_display_get_horizontal_resolution(NULL),
        (int) lv_display_get_vertical_resolution(NULL), lumilang_dpi());

    /* Restart is the only destructive thing here, so it sits at the far end of
     * the sheet from the row people actually touch - TOUCH.md rule 8, distance
     * as the cheap defence. It is not a confirmation because a restart is
     * recoverable: the panel comes back. */
    n += snprintf(s_view + n, VIEW_MAX - n,
        "{\"t\":\"spacer\"},"
        "{\"t\":\"button\",\"id\":\"set_restart\",\"w\":\"fill\",\"h\":\"10mm\","
        "\"s\":\"warn\",\"text\":\"Restart\","
        "\"on\":{\"tap\":{\"emit\":\"" V_RESTART "\"}}}");

    snprintf(s_view + n, VIEW_MAX - n, "]}}");
}

bool ui_settings_visible(void)
{
    return s_sheet && !lv_obj_has_flag(s_sheet, LV_OBJ_FLAG_HIDDEN);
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
    if (!strcmp(verb, V_RESTART)) {
        ESP_LOGW(TAG, "restarting from the settings sheet");
        esp_restart();
        return true;
    }
    return false;
}
