/*
 * Device settings, pulled down from the top edge: one constant LumiLang document in the layer `sys_settings`.
 *
 * @req UI-3
 * @req DEV-9
 *
 * Panel-owned, not a plugin, so every image has it. LumiLang keeps the layer over every screen and draws nothing beneath it
 * while it covers the glass (UI-22). Values are read at open and sent as the layer's state, a pick patches the key it
 * moved and the bar's or pill's room, and an absent key hides a row the board lacks. Wi-Fi hands off to ui_wifi.c.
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

#include "ctrl_channel.h"
#include "display_options.h"
#include "display_test.h"
#include "esp_err.h"
#include "lumilang.h"
#include "fps_overlay.h"
#include "navbar.h"
#include "panel.h"
#include "panel_backlight.h"
#include "panel_outputs_esp.h"
#include "screen_confirm.h"
#include "board_io_orient.h"
#include "panel_time.h"
#include "plug.h"
#include "power_sleep.h"
#include "power_store.h"

static const char *TAG = "settings";
static const char *const LAYER = "sys_settings";

static bool s_light = true;
static bool s_up;   /* the layer holds the sheet: a refused load leaves it false */

/* Set when this sheet handed the whole screen to one of the panel's own
 * screens - today only the provisioning one. The set is still the active
 * plugin as far as plug.c is concerned, so without this the runtime believes
 * the home app is on the glass and answers a back gesture with "already home"
 * while a completely different screen is showing. That is the specific kind of
 * lie DEV-9 is about: not a blank panel, but a panel saying something true of
 * a state it is no longer in. */
static bool s_handed_off;

/* Only the panel's own verbs, and they are all prefixed: `sys.` reaches main.c
 * only from a document loaded as the firmware's own (a local load). */
#define VERB_CLOSE      "sys.close"
#define VERB_HOME       "sys.home"
#define VERB_WIFI       "sys.wifi"
#define VERB_LIGHT      "sys.light"
#define VERB_RESTART    "sys.restart"
#define VERB_NAVIGATION "sys.nav"
#define VERB_OTA        "sys.ota_check"
#define VERB_FPS        "sys.fps"
#define VERB_SLEEP      "sys.sleep"     /* the sleep field's submit, like the rotation's: the pick arrives as text */
#define VERB_INTERVAL   "sys.checkin"

/* A row that is a button, its name on the left and `value` on the right. */
#define VALUE_ROW(id, extra, verb, name, value_id, value)                                                          \
    "{\"type\":\"button\",\"id\":\"" id "\"," extra "\"class\":\"row\",\"on\":{\"tap\":{\"emit\":\"" verb "\"}},"  \
    "\"children\":[{\"type\":\"row\",\"class\":\"line\",\"children\":["                                         \
    "{\"type\":\"label\",\"text\":\"" name "\",\"class\":\"v\"},{\"type\":\"spacer\"},"                        \
    "{\"type\":\"label\"," value_id "\"text\":\"" value "\",\"class\":\"k\"}]}]},"
/* A line of an info block: what on the left, the state key `key` on the right. */
#define INFO_LINE(extra, name, id, key)                                                                            \
    "{\"type\":\"row\"," extra "\"class\":\"pair\",\"children\":["                                               \
    "{\"type\":\"label\",\"text\":\"" name "\",\"class\":\"k\"},{\"type\":\"spacer\"},"                         \
    "{\"type\":\"label\",\"id\":\"" id "\",\"text\":\"{" key "}\",\"class\":\"v\"}]}"
/* A labelled segmented field, bound to the state key `key` and shown while the state holds `shown`. */
#define FIELD(name, id, options, key, shown, verb)                                                                 \
    "{\"type\":\"col\",\"hidden\":\"{!has(" shown ")}\",\"class\":\"field\","                                     \
    "\"children\":[{\"type\":\"label\",\"text\":\"" name "\",\"class\":\"k\"},"                                \
    "{\"type\":\"input\",\"id\":\"" id "\",\"kind\":\"segmented\",\"class\":\"wide\","                         \
    "\"options\":[" options "],\"value\":{\"$\":\"" key "\"},\"on\":{\"submit\":\"" verb "\"}}]},"
#define HIDDEN_UNLESS(key) "\"hidden\":\"{!has(" key ")}\","

/* Every row is 7 mm, the floor, or a 320x240 sheet has Restart below the glass (TOUCH.md rule 15); Restart sits at the
 * far end from the rows people touch (rule 8); `on-accent` and `fg` on `surface-1`, `danger` outlined, are graded pairs
 * (UI-11). The root's opaque ground lets LumiLang skip the app beneath (UI-22); the rows scroll (UI-5) in what the
 * navigation layer above leaves: the bar's `bar` px, or the edge pill's height, as it takes taps (TOUCH.md rule 22). */
#define QUOTED(value)  #value
#define TEXT_OF(value) QUOTED(value)
static const char SHEET[] =
    "{\"lumilang\":1,\"id\":\"settings\","
    "\"classes\":{"
    "\"h\":{\"font\":\"title\",\"color\":\"fg\"},"
    "\"k\":{\"font\":\"label\",\"color\":\"muted\"},"
    "\"v\":{\"font\":\"label\",\"color\":\"fg\"},"
    "\"wide\":{\"width\":\"fill\",\"height\":\"7mm\"},"
    "\"row\":{\"width\":\"fill\",\"height\":\"7mm\",\"background-color\":\"surface-1\",\"border-radius\":\"1mm\",\"padding\":4},"
    "\"line\":{\"width\":\"fill\",\"align\":\"center\",\"gap\":\"1mm\"},"
    "\"pair\":{\"width\":\"fill\",\"gap\":\"1mm\"},"
    "\"field\":{\"width\":\"fill\",\"align\":\"start\",\"gap\":\"0.3mm\"},"
    "\"info\":{\"width\":\"fill\",\"gap\":\"0.3mm\",\"background-color\":\"surface-1\",\"border-radius\":\"1mm\",\"padding\":2},"
    "\"go\":{\"background-color\":\"accent\",\"border-radius\":\"1mm\",\"color\":\"on-accent\"},"
    "\"warn\":{\"width\":\"fill\",\"height\":\"7mm\",\"background-color\":\"surface-1\",\"border-radius\":\"1mm\",\"color\":\"fg\","
    "\"border-color\":\"danger\",\"border-width\":\"0.4mm\"}},"
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"style\":{\"background-color\":\"bg\"},\"gap\":0,\"children\":["
    "{\"type\":\"col\",\"id\":\"set_sheet\",\"width\":\"fill\",\"grow\":1,\"padding\":\"0.5mm\",\"scroll\":\"y\",\"gap\":\"2mm\",\"children\":["
    /* Rule 18: a visible control leaves the sheet; the gesture that opened it is a shortcut. */
    "{\"type\":\"row\",\"class\":\"line\",\"children\":["
    "{\"type\":\"label\",\"id\":\"set_title\",\"text\":\"Device\",\"class\":\"h\"},{\"type\":\"spacer\"},"
    "{\"type\":\"button\",\"id\":\"set_close\",\"width\":\"12mm\",\"height\":\"7mm\",\"class\":\"go\","
    "\"text\":\"" LV_SYMBOL_UP "\",\"on\":{\"tap\":{\"emit\":\"" VERB_CLOSE "\"}}}]},"
    /* Home, because a document may claim the back and home swipes (UI-53). */
    "{\"type\":\"button\",\"id\":\"set_home\",\"class\":\"row\","
    "\"on\":{\"tap\":{\"emit\":\"" VERB_HOME "\"}},"
    "\"children\":[{\"type\":\"label\",\"text\":\"" LV_SYMBOL_HOME "  Home\",\"class\":\"v\"}]},"
    VALUE_ROW("set_wifi", "", VERB_WIFI, "Wi-Fi", "\"id\":\"set_net\",", "{network}")
    "{\"type\":\"col\",\"class\":\"info\",\"children\":["
    INFO_LINE("", "time", "set_time", "time") "," INFO_LINE("", "sntp", "set_sntp", "sntp") "]},"
    VALUE_ROW("set_nav", "", VERB_NAVIGATION, "Navigation", "\"id\":\"set_navv\",", "{navigation}")
    VALUE_ROW("set_fps", "", VERB_FPS, "FPS chart", "\"id\":\"set_fpsv\",", "{fps}")   /* @req UI-33 */
    FIELD("Rotation", "set_rot", "\"0\",\"90\",\"180\",\"270\"", "rotation", "rotation", SETTINGS_VERB_ROTATE)   /* @req UI-115 */
    VALUE_ROW("set_dtest", HIDDEN_UNLESS("display_test"), DISPLAY_TEST_VERB, "Display test", "", LV_SYMBOL_RIGHT)   /* @req UI-118 */
    VALUE_ROW("set_display", HIDDEN_UNLESS("display_options"), DISPLAY_OPTIONS_VERB, "Display", "", LV_SYMBOL_RIGHT)   /* @req UI-119 */
    FIELD("Sleep", "set_sleep", "\"off\",\"deep\"", "sleep", "sleep", VERB_SLEEP)   /* @req PWR-3 */
    FIELD("Check in every", "set_checkin", "\"5 min\",\"15 min\",\"1 hour\",\"4 hours\"", "checkin", "sleep", VERB_INTERVAL)
    VALUE_ROW("set_ota", "", VERB_OTA, "Check for updates", "\"id\":\"set_otav\",", "{update}")   /* @req OTA-3 */
    /* @req UI-120: a slider where the board dims, else the on/off row; the bench has no light, so neither. */
    "{\"type\":\"col\"," HIDDEN_UNLESS("level") "\"class\":\"field\",\"children\":["
    "{\"type\":\"label\",\"text\":\"Backlight\",\"class\":\"k\"},"
    "{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\",\"children\":["
    /* The side strips (4 mm) are the system's: a drag that starts in one is a back or home swipe. */
    "{\"type\":\"box\",\"width\":\"4.5mm\",\"height\":\"1mm\"},"
    "{\"type\":\"slider\",\"id\":\"set_bright\",\"grow\":1,\"height\":\"7mm\",\"value\":{\"$\":\"level\"},"
    "\"on\":{\"change\":{\"emit\":\"" SETTINGS_VERB_BRIGHTNESS "\"}}},"
    "{\"type\":\"box\",\"width\":\"4.5mm\",\"height\":\"1mm\"}]}]},"
    VALUE_ROW("set_light", HIDDEN_UNLESS("switch"), VERB_LIGHT, "Backlight", "\"id\":\"set_lightv\",", "{light}")
    /* PLG-5's set id where somebody diagnosing a panel looks for it; `control` only in an image with a transport (NET-3). */
    "{\"type\":\"col\",\"class\":\"info\",\"children\":["
    INFO_LINE("", "image", "set_ver", "image") "," INFO_LINE("", "set", "set_setid", "set") ","
    INFO_LINE("", "store", "set_store", "store") "," INFO_LINE(HIDDEN_UNLESS("control"), "control", "set_link", "control") ","
    INFO_LINE("", "light", "set_lightv", "light") "]},"
    "{\"type\":\"button\",\"id\":\"set_restart\",\"class\":\"warn\","
    "\"text\":\"Restart\",\"on\":{\"tap\":{\"emit\":\"" VERB_RESTART "\"}}}]},"
    "{\"type\":\"box\",\"height\":\"{bar}\"},"   /* @req UI-22 */
    "{\"type\":\"box\",\"hidden\":\"{pill == 0}\",\"height\":\"" TEXT_OF(NAVBAR_TARGET_MM) "mm\"}]}}";

/* The state the sheet reads, written as JSON into `text`; a value that does not fit is cut, never overrun. */
typedef struct {
    char *text;
    size_t room;
    size_t used;
} state_writer_t;

static void put(state_writer_t *writer, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void put(state_writer_t *writer, const char *format, ...)
{
    if (writer->used >= writer->room) return;
    va_list arguments;
    va_start(arguments, format);
    int wrote = vsnprintf(writer->text + writer->used, writer->room - writer->used, format, arguments);
    va_end(arguments);
    writer->used = wrote < 0 ? writer->room : writer->used + (size_t) wrote;
}

/* `"key":"value"`, or `"key":null` for NULL, which a document reads as absent. */
static void put_text(state_writer_t *writer, const char *key, const char *value)
{
    const char *comma = writer->used > 1 ? "," : "";
    if (!value) {
        put(writer, "%s\"%s\":null", comma, key);
        return;
    }
    char escaped[6 * 32 + 8];   /* an SSID's every byte may escape to six */
    lumilang_json_escape(escaped, sizeof escaped, value);
    put(writer, "%s\"%s\":\"%s\"", comma, key, escaped);
}

static void put_number(state_writer_t *writer, const char *key, int value)
{
    put(writer, "%s\"%s\":%d", writer->used > 1 ? "," : "", key, value);
}

/* The sheet's bottom room: the bar as navbar_apply() told LumiLang, in document pixels, and whether the edge pill is up. */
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

/* @req PWR-3. The check-in intervals the sheet offers; Home Assistant may set others and the field then marks none. */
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

/* Network, clock and its source. panel_time_clock(), not panel_time_now(): `01 Jan 1970 00:04` is the diagnostic. Read
 * once at open, no timer (UI-13): reopening the sheet is the refresh. */
static void put_network_and_time(state_writer_t *writer)
{
    char ssid[33] = "";
    bool up = panel_wifi_is_connected();
    if (up) panel_wifi_ssid(ssid, sizeof ssid);
    put_text(writer, "network", up ? ssid : panel_wifi_have_creds() ? "not connected" : "no network set up");

    time_t now = panel_time_clock();
    struct tm calendar;
    localtime_r(&now, &calendar);
    char when[32];
    strftime(when, sizeof when, "%d %b %Y   %H:%M", &calendar);
    put_text(writer, "time", when);

    /* Three states, three sentences: no route out and a clock never asked for have different owners. */
    char uptime[16], sntp[40];
    say_elapsed(uptime, sizeof uptime, esp_timer_get_time() / 1000000, "");
    panel_time_state_t clock = panel_time_state();
    snprintf(sntp, sizeof sntp, clock == PANEL_TIME_SYNCED ? "answered, up %s" : clock == PANEL_TIME_WAITING ? "no answer in %s" : "nothing asked, up %s", uptime);
    put_text(writer, "sntp", sntp);
}

/* The update check and what this image is. `held` beside the version while the watch holds it (OTA-5); the store's
 * origin without its scheme, cut in the middle where it is long, since host and channel sit at the two ends. */
static void put_image(state_writer_t *writer)
{
    char checked[24];
    int64_t since = panel_ota_seconds_since_check();
    if (panel_ota_in_progress()) snprintf(checked, sizeof checked, "checking...");
    else if (since < 0) snprintf(checked, sizeof checked, "never");
    else say_elapsed(checked, sizeof checked, since, " ago");
    put_text(writer, "update", checked);

    const esp_app_desc_t *description = esp_app_get_description();
    char version[48];
    snprintf(version, sizeof version, "%s%s", description && description->version[0] ? description->version : "?", panel_ota_held() ? " held" : "");
    put_text(writer, "image", version);
    put_text(writer, "set", g_plug_set_id);

    const char *origin = panel_store_origin();
    origin += !strncmp(origin, "https://", 8) ? 8 : !strncmp(origin, "http://", 7) ? 7 : 0;
    char store[64];
    snprintf(store, sizeof store, "%s", origin);
    if (strlen(store) > 30) {
        memmove(store + 14, "...", 3);
        memmove(store + 17, origin + strlen(origin) - 13, 14);
    }
    put_text(writer, "store", store);
    const char *link = ctrl_link_state();   /* printable ASCII already (cap_control_link_set()) */
    if (link) put_text(writer, "control", link);
}

/* The rows a board has and their values: an absent key hides its row. */
static void put_rows(state_writer_t *writer)
{
    put_text(writer, "navigation", navbar_mode_name(navbar_mode()));
    put_bar(writer);
    put_text(writer, "fps", fps_overlay_enabled() ? "on" : "off");   /* @req UI-33 */
    board_io_orientation_t turn;
    if (panel_orient_live_capable() && panel_orient_state(&turn)) put(writer, ",\"rotation\":\"%d\"", turn.degrees);   /* @req UI-115 @req UI-18 */
    if (display_test_available(panel_display_is_epd())) put_number(writer, "display_test", 1);   /* @req UI-118 */
    if (display_options_available()) put_number(writer, "display_options", 1);   /* @req UI-119 */
    if (panel_display_is_epd()) {   /* @req PWR-3: only a panel that can sleep, an e-paper one */
        put_text(writer, "sleep", power_text(true));
        put_text(writer, "checkin", power_text(false));
    }
    if (panel_backlight_dims()) put_number(writer, "level", panel_backlight_level());   /* @req UI-120 */
#if !PANEL_SIM
    else put_number(writer, "switch", 1);
#endif
    put_text(writer, "light", light_text());
}

/* Every value the sheet shows, as one state; NULL with no memory for it. */
static char *sheet_state(void)
{
    enum { STATE_ROOM = 1024 };   /* every value at its longest, the SSID escaped */
    state_writer_t writer = { .text = malloc(STATE_ROOM), .room = STATE_ROOM };
    if (!writer.text) return NULL;
    put(&writer, "{");
    put_network_and_time(&writer);
    put_rows(&writer);
    put_image(&writer);
    put(&writer, "}");
    return writer.text;
}

/* The one key a pick moved, and the bar and pill a navigation pick may have moved; LUMILANG_ERR_INVALID_STATE means no sheet
 * is up any more. */
static void patch_text(const char *key, const char *value)
{
    char text[64];
    state_writer_t writer = { .text = text, .room = sizeof text };
    put(&writer, "{");
    put_text(&writer, key, value);
    put_bar(&writer);
    put(&writer, "}");
    if (lumilang_layer_patch(LAYER, text) == LUMILANG_ERR_INVALID_STATE) s_up = false;
}

bool ui_settings_visible(void)
{
    /* @lv-obj-del SH1 ui_settings_visible.arm: lv_obj_has_flag -> s_up */
    return s_up;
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
    /* @lv-obj-del SH1 uncover_app,drop_sheet: lv_obj_remove_flag lv_obj_remove_event_cb lv_obj_add_flag lv_obj_delete_async -> lumilang_layer_close */
    lumilang_layer_close(LAYER);
    s_up = false;
}

void ui_settings_show(void)
{
    char *state = sheet_state();
    lumilang_report_t report;
    /* @lv-obj-del SH1 ui_settings_show.arm: lv_obj_create lv_obj_remove_flag*3 lv_obj_set_size lv_obj_align lv_obj_set_user_data -> lumilang_layer_load */
    /* @lv-obj-del SH1 ui_settings_show.arm: lv_obj_set_style_border_width lv_obj_set_style_radius lv_obj_move_foreground -> lumilang_layer_load */
    /* @lv-obj-del SH1 cover_app: lv_obj_get_child_count lv_obj_get_child lv_obj_has_flag lv_obj_add_flag lv_obj_add_event_cb -> lumilang_layer_load */
    /* @lv-obj-del SH1 cover_app: lv_obj_area_is_visible lv_obj_refr lv_obj_remove_flag*2 lv_obj_add_flag lv_obj_mark_layout_as_dirty*3 -> lumilang_layer_load */
    /* @lv-obj-del SH1 cover_app: lv_obj_get_parent lv_obj_invalidate lv_obj_is_layout_positioned -> lumilang_layer_load */
    lumilang_err_t result = state ? lumilang_layer_load(LAYER, SHEET, state, &report) : LUMILANG_ERR_NO_MEM;
    free(state);
    s_up = result == LUMILANG_OK;
    if (!s_up) {
        /* DEV-9: a refused load leaves no layer up, so the app stays on the glass. */
        ESP_LOGE(TAG, "the settings sheet did not render (%s)", esp_err_to_name(result));
        return;
    }
    printf("@@SETTINGS {\"open\":true}\n");
    fflush(stdout);
}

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

bool ui_settings_text(const char *verb, const char *pick)
{
    if (verb && power_pick(verb, pick)) {
        return true;
    }
    if (!verb || strcmp(verb, SETTINGS_VERB_ROTATE)) {
        return false;
    }
    char *end = NULL;
    long degrees = pick ? strtol(pick, &end, 10) : 0;
    s_pick = end && end != pick && !*end ? (int) degrees : -1;
    lv_async_call(apply_pick, NULL);   /* the field is still inside its own event, and a turn loads the sheet again */
    return true;
}

/* @req UI-120. The slider's level, kept at once; the sheet shows no other value of it. */
bool ui_settings_value(const char *verb, double value)
{
    if (!verb || strcmp(verb, SETTINGS_VERB_BRIGHTNESS)) {
        return false;
    }
    int level = (int) (value + 0.5);
    panel_backlight_set(level < 1 ? 1 : level);
    return true;
}

/* A turn changes the glass, so the sheet is loaded again for it rather than patched. */
void ui_settings_turned(void)
{
    if (ui_settings_visible()) {
        ui_settings_show();
    }
    display_options_turned();   /* @req UI-119 */
}

/* The verb dispatch itself, plus whether the app underneath needs telling: only VERB_NAVIGATION sets `*refresh_app`
 * (a rotation tells the app in panel_rotation.c), so ui_settings_event() calls plug_refresh(NULL) in one place. */
static bool dispatch_verb(const char *verb, bool *refresh_app)
{
    if (!verb) {
        return false;
    }
    if (!strcmp(verb, VERB_CLOSE)) {
        ui_settings_hide();
        return true;
    }
    if (!strcmp(verb, VERB_WIFI)) {
        /* The provisioning screen loads a screen of its own, so the sheet comes off first. */
        ui_settings_hide();
        s_handed_off = true;
        ui_wifi_show();
        return true;
    }
    if (!strcmp(verb, VERB_LIGHT)) {
#if PANEL_SIM
        ESP_LOGI(TAG, "no backlight on the bench");
#else
        s_light = !s_light;
        panel_display_backlight(s_light);
        patch_text("light", light_text());
#endif
        return true;
    }
    if (!strcmp(verb, VERB_OTA)) {
        /* One OTA path, asked from two screens (ui_clock.c's button too). Not patched: a check only just started has
         * not finished, and the row's `checking...` is read at the next open. */
        ESP_LOGI(TAG, "checking for an update from the settings sheet");
        panel_ota_start(NULL);
        return true;
    }
    if (!strcmp(verb, VERB_NAVIGATION)) {
        /* gesture -> buttons -> edge -> gesture, applied and stored at once; a round panel refuses buttons and lands on
         * edge, so the row says what was applied. The bar inset is read at the app's next load, hence the refresh. */
        static const nav_mode_t next[] = { NAV_BUTTONS, NAV_EDGE, NAV_GESTURE };
        nav_mode_t mode = next[navbar_mode()];
        navbar_apply(mode, !strcmp(lumilang_screen().shape, "round"));
        panel_pref_nav_store(navbar_mode_name(navbar_mode()));
        *refresh_app = true;
        patch_text("navigation", navbar_mode_name(navbar_mode()));
        return true;
    }
    if (!strcmp(verb, VERB_FPS)) {
        bool on = !fps_overlay_enabled();
        fps_overlay_set_enabled(on);
        panel_pref_fps_store(on);
        patch_text("fps", on ? "on" : "off");
        return true;
    }
    if (!strcmp(verb, VERB_RESTART)) {
        ESP_LOGW(TAG, "restarting from the settings sheet");
        panel_restart_planned();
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
