/*
 * Device settings, pulled down from the top edge: one constant LumiLang document in the layer `sys_settings`.
 *
 * @req UI-3
 * @req DEV-9
 * @req OTA-18
 *
 * Panel-owned, not a plugin, so every image has it. LumiLang keeps the layer over every screen and draws nothing beneath it
 * while it covers the glass (UI-22). Values are read at open and sent as the layer's state, a pick patches the key it
 * moved and the bar's or pill's room, and an absent key hides a row the board lacks. Wi-Fi hands off to ui_wifi.c.
 */
#include "control_hand.h"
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
#include "panel_gesture.h"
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

static bool s_light = true;
static bool s_up;   /* the layer holds the sheet: a refused load leaves it false */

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
#define VERB_CHANNEL        "sys.channel"          /* @req OTA-18 */
#define VERB_CHANNEL_GO     "sys.channel_dev"
#define VERB_CHANNEL_CANCEL "sys.channel_cancel"
#define VERB_CHANNEL_UNPIN  "sys.channel_unpin"

/* screens/sys_settings.lumi.json: every row is 7 mm, the floor, or a 320x240 sheet has Restart below the glass (TOUCH.md
 * rule 15); Restart sits at the far end from the rows people touch (rule 8); `on-accent` and `fg` on `surface-1`, `danger`
 * outlined, are graded pairs (UI-11). The root's opaque ground lets LumiLang skip the app beneath (UI-22); the rows scroll
 * (UI-5) in what the navigation layer above leaves: the bar's `bar` px, or the edge pill's 7 mm (NAVBAR_TARGET_MM), as
 * it takes taps (TOUCH.md rule 22). */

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

/* @req PWR-3. The check-in intervals the sheet offers; the server may set others and the field then marks none. */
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

    /* Three states, three sentences: no route out and a clock never asked for have different owners. Synced names its source. */
    char uptime[16], sntp[40];
    say_elapsed(uptime, sizeof uptime, esp_timer_get_time() / 1000000, "");
    panel_time_state_t clock = panel_time_state();
    static const char *const sources[] = {"set", "NTP", "server"};   /* HA-40: which clock set it, by panel_time_source_t */
    _Static_assert(PANEL_TIME_FROM_SERVER == sizeof sources / sizeof *sources - 1, "one name per source");
    if (clock == PANEL_TIME_SYNCED) snprintf(sntp, sizeof sntp, "%s, up %s", sources[panel_time_source()], uptime);
    else snprintf(sntp, sizeof sntp, clock == PANEL_TIME_WAITING ? "no answer in %s" : "nothing asked, up %s", uptime);
    put_text(writer, "sntp", sntp);
}

/* @req OTA-3. The Updates from row: the stored source, "server decides" while a server manages the panel (OTA-24). */
static const char *source_label(void)
{
    if (panel_ota_source() != UPDATE_SOURCE_SITE) return panel_ota_source_name();
    return panel_ota_managed() ? "server decides" : "lumilang.ai";
}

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

#if PANEL_UPDATE_CHANNEL
enum { ASK_NONE, ASK_DEVELOPMENT, ASK_UNPIN };
static int s_channel_asking;        /* which confirm is showing */
static const char *s_channel_say = "";   /* why the last switch did not happen, a literal; cleared when the sheet closes */

/* @req OTA-18. Firmware channel row, the last switch's note and the Development confirm, whose words are what the owner agrees to. */
static void put_channel(state_writer_t *writer)
{
    const char *channel = panel_ota_channel();
    put_text(writer, "channel", panel_ota_held() ? "hand build - held" : panel_ota_in_progress() ? "checking..."
             : !strcmp(channel, "stable") ? "Production" : !strcmp(channel, "dev") ? "Development" : channel);
    const char *say = s_channel_say[0] ? s_channel_say : panel_ota_rolled_back()[0] ? "last try failed" : "";
    if (say[0]) put_text(writer, "note", say);
    if (s_channel_asking == ASK_DEVELOPMENT) put_number(writer, "ask", 1);
    if (s_channel_asking == ASK_UNPIN) {   /* the pinned address after the store's origin, its last 30 characters */
        char pinned[128];
        panel_store_channel(pinned, sizeof pinned);
        size_t origin = strlen(panel_store_origin());
        const char *tail = !strncmp(pinned, panel_store_origin(), origin) ? pinned + origin : pinned;
        put_text(writer, "pin", strlen(tail) > 30 ? tail + strlen(tail) - 30 : tail);
    }
}

/* @req OTA-18. The ask and the note sit at the sheet's top: where one opens, closes or speaks, the sheet starts there. */
static void show_channel(bool asked)
{
    if (asked || s_channel_asking || s_channel_say[0]) lumilang_layer_close(LAYER);   /* a load over a layer that is up keeps its scroll */
    ui_settings_show();
}

/* Whether the row's next tap opens a question (SEC-63): from Production the developer channel, from a pinned image its release. */
static bool channel_asks(void)
{
    const char *channel = panel_ota_channel();
    return !strcmp(channel, "stable") || (!strcmp(channel, "pinned") && !panel_ota_held());
}

/* @req OTA-18. A tap on the row, a confirm or its cancel. The ask itself is panel_ota.c's; what it refuses is said at the top. */
static bool channel_event(const char *verb)
{
    bool asked = s_channel_asking != ASK_NONE;
    s_channel_say = "";
    if (!strcmp(verb, VERB_CHANNEL)) {
        const char *channel = panel_ota_channel();
        s_channel_asking = !strcmp(channel, "stable") ? ASK_DEVELOPMENT : !strcmp(channel, "pinned") && !panel_ota_held() ? ASK_UNPIN : ASK_NONE;
        if (!s_channel_asking) s_channel_say = panel_ota_channel_ask("stable");
    } else if (!strcmp(verb, VERB_CHANNEL_GO)) {
        s_channel_asking = ASK_NONE;
        s_channel_say = panel_ota_channel_ask("dev");
    } else if (!strcmp(verb, VERB_CHANNEL_UNPIN)) {
        s_channel_asking = ASK_NONE;
        s_channel_say = panel_ota_unpin();
    } else if (!strcmp(verb, VERB_CHANNEL_CANCEL)) {
        s_channel_asking = ASK_NONE;
    } else {
        return false;
    }
    if (!s_channel_say) s_channel_say = "";
    show_channel(asked);
    return true;
}
#endif

/* @req UI-194. The look, and on colour glass the mode, the schedule's times while scheduled and the sun's while by the sun. */
static void put_theme(state_writer_t *writer)
{
    const theme_choice_t *choice = plug_view_theme_choice();
    const theme_server_t *server = plug_view_theme_server();
    put_text(writer, "look", lumilang_theme_cfg()->direction);
    if (panel_display_is_epd()) return;
    put_text(writer, "theme_mode", theme_mode_name(choice->mode));
    if (choice->mode == THEME_BY_SCHEDULE)
        put(writer, ",\"dark_from\":\"" THEME_CLOCK_FORMAT "\",\"light_from\":\"" THEME_CLOCK_FORMAT "\"", THEME_CLOCK(choice->dark_from),
            THEME_CLOCK(choice->light_from));
    else if (choice->mode == THEME_BY_SUN && server->sunrise == THEME_NO_MINUTE)
        put_text(writer, "sun", "no times from the server yet");
    else if (choice->mode == THEME_BY_SUN)
        put(writer, ",\"sun\":\"" THEME_CLOCK_FORMAT " to " THEME_CLOCK_FORMAT "\"", THEME_CLOCK(server->sunrise), THEME_CLOCK(server->sunset));
}

/* The rows a board has and their values: an absent key hides its row. */
static void put_rows(state_writer_t *writer)
{
    put_text(writer, "navigation", navbar_mode_name(navbar_mode()));
    put_bar(writer);
    put_text(writer, "fps", fps_overlay_enabled() ? "on" : "off");   /* @req UI-33 */
    put_theme(writer);
    board_io_orientation_t turn;
    if (panel_orient_live_capable() && panel_orient_state(&turn)) put(writer, ",\"rotation\":\"%d\"", turn.degrees);   /* @req UI-115 @req UI-18 */
    if (display_test_available(panel_display_is_epd())) put_number(writer, "display_test", 1);   /* @req UI-118 */
    if (display_options_available()) put_number(writer, "display_options", 1);   /* @req UI-119 */
    if (panel_touch_test_available()) put_number(writer, "touch_test", 1);   /* @req HW-191 */
    if (ui_server_available()) put_number(writer, "join", 1);   /* @req PROV-2 */
    if (ui_server_forgettable()) put_number(writer, ui_server_forget_asking() ? "forget_ask" : "forget", 1);   /* @req SEC-36 */
    if (panel_display_is_epd()) {   /* @req PWR-3: only a panel that can sleep, an e-paper one */
        put_text(writer, "sleep", power_text(true));
        put_text(writer, "checkin", power_text(false));
    }
    if (panel_backlight_dims()) put_number(writer, "level", panel_backlight_level());   /* @req UI-120 */
#if !PANEL_SIM
    else put_number(writer, "switch", 1);
#endif
    put_text(writer, "light", light_text());
#if PANEL_UPDATE_CHANNEL
    put_channel(writer);
#endif
}

/* Every value the sheet shows, as one state; NULL with no memory for it. */
static char *sheet_state(void)
{
    enum { STATE_ROOM = 1296 };   /* every value at its longest, the SSID escaped */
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

void ui_settings_hand_off(void)
{
    s_handed_off = true;
}

void ui_settings_took_back(void)
{
    s_handed_off = false;
}

/* An update check holds the memory the sheet needs for some seconds: the pill says it is coming, the app stays on the glass,
 * and the sheet opens once the memory is back. A press or another document ends the wait. @req DEV-72 */
#define SHEET_TRIES    20
#define SHEET_RETRY_MS 500
static lv_timer_t *s_again;
static uint8_t s_tries;
static uint64_t s_over;   /* the document it waits over */

static void show_settle(panel_say_t say)
{
    bool waited = PANEL_WAITS_FOR_ROOM && s_again;
    if (waited || say == PANEL_SAY_NO_ROOM) panel_gesture_say(say, 4000);
    if (waited) lv_timer_delete(s_again);
    s_again = NULL;
    s_tries = 0;
}

static void show_again(lv_timer_t *timer)
{
    (void) timer;
    if (panel_gesture_saying() == PANEL_SAY_OPENING && lumilang_doc_id() == s_over) ui_settings_show();
    else show_settle(PANEL_SAY_NOTHING);
}

static bool show_waits(void)
{
    if (!s_again && !(s_again = lv_timer_create(show_again, SHEET_RETRY_MS, NULL))) return false;
    s_over = lumilang_doc_id();
    if (++s_tries > SHEET_TRIES) return false;
    panel_gesture_say(PANEL_SAY_OPENING, SHEET_TRIES * SHEET_RETRY_MS);
    return true;
}

void ui_settings_hide(void)
{
#if PANEL_UPDATE_CHANNEL
    s_channel_asking = ASK_NONE;
    s_channel_say = "";
#endif
    /* @lv-obj-del SH1 uncover_app,drop_sheet: lv_obj_remove_flag lv_obj_remove_event_cb lv_obj_add_flag lv_obj_delete_async -> lumilang_layer_close */
    lumilang_layer_close(LAYER);
    show_settle(PANEL_SAY_NOTHING);
    s_up = false;
}

void ui_settings_show(void)
{
#if PANEL_UPDATE_CHANNEL
    hand_channel_asks(channel_asks);   /* SEC-63: from here on the row says whether a tap on it asks */
#endif
    lumilang_screen_rest();   /* the sheet covers the glass: without PSRAM the app under it gives up its records @req CAP-6 */
    panel_gesture_ready();    /* the pill that says it waits, before the sheet takes the room */
    char *state = sheet_state();
    lumilang_report_t report;
    /* @lv-obj-del SH1 ui_settings_show.arm: lv_obj_create lv_obj_remove_flag*3 lv_obj_set_size lv_obj_align lv_obj_set_user_data -> builtin_layer_load */
    /* @lv-obj-del SH1 ui_settings_show.arm: lv_obj_set_style_border_width lv_obj_set_style_radius lv_obj_move_foreground -> builtin_layer_load */
    /* @lv-obj-del SH1 cover_app: lv_obj_get_child_count lv_obj_get_child lv_obj_has_flag lv_obj_add_flag lv_obj_add_event_cb -> builtin_layer_load */
    /* @lv-obj-del SH1 cover_app: lv_obj_area_is_visible lv_obj_refr lv_obj_remove_flag*2 lv_obj_add_flag lv_obj_mark_layout_as_dirty*3 -> builtin_layer_load */
    /* @lv-obj-del SH1 cover_app: lv_obj_get_parent lv_obj_invalidate lv_obj_is_layout_positioned -> builtin_layer_load */
    lumilang_err_t result = state ? builtin_layer_load(LAYER, state, &report) : LUMILANG_ERR_NO_MEM;
    free(state);
    s_up = result == LUMILANG_OK;
    if (!s_up) {
        /* DEV-9: a refused load leaves no layer up, so the app stays on the glass. */
        if (s_tries % SHEET_TRIES == 0) ESP_LOGE(TAG, "the settings sheet did not render (%s)", esp_err_to_name(result));   /* first and last */
        if (PANEL_WAITS_FOR_ROOM && result == LUMILANG_ERR_NO_MEM && show_waits()) return;
        show_settle(result == LUMILANG_ERR_NO_MEM ? PANEL_SAY_NO_ROOM : PANEL_SAY_NOTHING);
        return;
    }
    show_settle(PANEL_SAY_NOTHING);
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

static theme_choice_t s_theme_pick;   /* @req UI-194: worn on the next LVGL pass, outside the field's own event */

/* Loaded again rather than patched: LumiLang rebuilds the retained document on a theme, not a layer's copies of its colours. */
static void apply_theme_pick(void *unused)
{
    (void) unused;
    if (!panel_theme_pick(&s_theme_pick)) ESP_LOGE(TAG, "theme choice not stored");   /* a refused pick is the stored choice: no write */
    if (s_up) ui_settings_show();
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

bool ui_settings_text(const char *verb, const char *pick)
{
    if (verb && (power_pick(verb, pick) || theme_pick(verb, pick))) {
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
        /* One OTA path, asked from this sheet; ui_settings_service() keeps the row at what it is doing. */
        ESP_LOGI(TAG, "checking for an update from the settings sheet");
        panel_ota_start(NULL);
        return true;
    }
    if (!strcmp(verb, VERB_SOURCE)) {
        panel_ota_source_set((update_source_t) ((panel_ota_source() + 1) % UPDATE_SOURCE_COUNT));
        patch_text("source", source_label());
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
#if PANEL_UPDATE_CHANNEL
    if (channel_event(verb)) return true;
#endif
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
void ui_settings_service(void)
{
    follow_check();
#if PANEL_UPDATE_CHANNEL
    static uint32_t seen;
    bool ended = seen != panel_ota_channel_serial();
    seen = panel_ota_channel_serial();
    if (ended && ui_settings_visible()) {
        s_channel_say = panel_ota_channel_note();
        show_channel(false);
    }
#endif
}
