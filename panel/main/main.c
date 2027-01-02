/* @req HW-1
 *
 * What a board does once the probe has told it what it is.
 *
 * The order here is the whole design. The panel comes up first, because a
 * board that shows nothing while it thinks about Wi-Fi looks broken. Wi-Fi
 * comes second and does not block: a panel with no network is still a panel.
 * The clock waits for the network because it has to. And confirming the
 * firmware comes last, once enough of the system has proved it works that
 * keeping it is a better bet than rolling back.
 */
#include <stdio.h>
#include <string.h>

#include "builtin_doc.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "esp_err.h"
#include "esp_event.h"
#include "lumilang.h"
#include "lumilang_imath.h"
#include "lumilang_icons.h"
#include "lumilang_assets.h"
#include "lvhook/pool_hook.h"
#include "lumilang_theme.h"
#include "panel_theme.h"
#include "images/icons_compiled.h"
#include "boot_screen.h"
#include "display_options.h"
#include "display_test.h"
#include "board_io_backlight.h"
#include "panel.h"
#include "panel_backlight.h"
#include "panel_outputs_esp.h"
#include "panel_rotation.h"
#include "screen_confirm.h"
#include "store_url.h"
#include "navbar.h"
#include "panel_gesture.h"
#include "panel_plug_req.h"
#include "panel_plug_install.h"
#include "panel_globals.h"
#include "ota_probation.h"
#include "ota_screen.h"
#include "panel_time.h"
#include "plug.h"
#include "plug_doc.h"
#include "plug_view.h"
#include "fps_overlay.h"

/* Outside the guard, and that is the change LAB-13 asks for: the control
 * channel is no longer a property of the emulated board. ctrl_channel.c
 * carries the verbs on every backend and opens nothing; a way in is either
 * composed into the set as a transport, or, on the bench, the console reader
 * below.
 * @req LAB-13 */
#include "crash_report.h"
#include "doc_guard.h"
#include "panel_wdog.h"
#include "pass_gauge.h"
#include "ctrl_channel.h"
#include "control_hand.h"
#include "power_sleep.h"

#include "app.h"
#include "pluginfs_esp_selftest.h"
#include "image_decode_selftest.h"

#if PANEL_SIM
#include "board.h"
#include "sim_control.h"
#endif

static const char *TAG = "panel";

/* Defined by cap_store, when a set asked for the `store` capability. Declared
 * here rather than included because the header ships with the capability and
 * is absent from an image composed without it; weak so the call above compiles
 * and links either way. */
__attribute__((weak)) void cap_store_provide(
    const char *(*origin)(void),
    void (*channel)(char *, size_t),
    bool (*set)(char *, size_t),
    esp_err_t (*follow)(const char *, char *, size_t));
#if PANEL_SIM
__attribute__((weak)) esp_err_t cap_tcp_up(void);   /* namecheck: ok the capability's own function */
#endif

/* ------------------------------------------------------------- the plugins
 *
 * panel/ is the application a composed set is built into, which it became by
 * absorbing plugin-host/ rather than by growing a second main. The runtime is
 * the same one: a table the composer generated, walked by plug.c, with no
 * plugin name anywhere in this file. What panel adds is everything a plugin
 * set could not reach before - a real board, Wi-Fi, the OTA path, and the
 * store that points it at a different set.
 */

/* A verb of one of the panel's own screens, taken by the screen it belongs to. */
static bool own_screen_event(const char *verb)
{
    return ui_settings_event(verb) || ui_boot_event(verb) || ui_wifi_event(verb) || ui_server_verb(verb, NULL);
}

/* LumiLang reports an emit; the core hands it to whichever plugin owns the
 * screen. The renderer stays ignorant of plugins and the plugin stays ignorant
 * of the renderer, which is the only reason either can be tested alone. */
static void on_emit(const char *verb, const char *from);
static void say_verb(const char *verb);
static void on_emit_value(const char *verb, const char *from, double value);
static void on_emit_text(const char *verb, const char *from, const char *text, bool secret);
static void theme_for_glass(void);

/* This panel's privileged verbs (restart, Wi-Fi and network setup, OTA, lock,
 * navigation) are honoured only from the documents it ships (lumilang_load_local());
 * from a store, share, MCP or AI document one is dropped, counted and logged,
 * whatever triggered it. @req SEC-20 */
static unsigned s_verbs_dropped;

#if PANEL_HOST_VERBS
/* The host's own `sys.` verbs, from its own documents only (verb_admitted() first); mkapk.py alone defines it. @req APP-37 */
bool panel_host_verb(const char *verb);
unsigned panel_verbs_dropped(void) { return s_verbs_dropped; }
#endif

/* A verb not acted on, said in the log with `why` and as `@@VERB<kind>`: false. */
static bool verb_refused(const lumilang_event_t *event, const char *kind, unsigned count, const char *why)
{
    ESP_LOGW(TAG, "refused '%s' from %s: %s (%u refused)", event->verb, event->from ? event->from : "?", why, count);
    char said[96];
    lumilang_json_escape(said, sizeof(said), event->verb);
    printf("@@VERB%s {\"v\":\"%s\",\"n\":%u}\n", kind, said, count);
    fflush(stdout);
    return false;
}

static bool verb_admitted(const lumilang_event_t *event)
{
    if (event->local || !event->verb || strncmp(event->verb, "sys.", 4)) return true;
    return verb_refused(event, "DROP", ++s_verbs_dropped, "only this panel's own screens send it");
}

/* A step that deletes a login, changes the server or the network, or grants access takes a press by hand: a press that came
 * over the control channel, in whole or in part, is refused and said. @req SEC-63 */
static unsigned s_verbs_remote;

static bool hand_admitted(const lumilang_event_t *event)
{
    const plug_entry_t *front = plug_active();
    const hand_app_t app = front ? (hand_app_t) { front->api->hand_verbs, front->api->own_view } : (hand_app_t) { NULL, NULL };
    if (hand_verb_admitted(event->verb, &app, event->local, event->from, lv_tick_get())) return true;
    return verb_refused(event, "HAND", ++s_verbs_remote, "it needs a press by hand on the panel's own screen");
}

static void on_event(const lumilang_event_t *event)
{
    if (!verb_admitted(event) || !hand_admitted(event)) return;
    if (event->kind == LUMILANG_EVENT_VALUE) on_emit_value(event->verb, event->from, event->value);
    else if (event->kind == LUMILANG_EVENT_TEXT) on_emit_text(event->verb, event->from, event->text, event->secret);
    else on_emit(event->verb, event->from);
}

/* The panel's own parts over the app, bottom to top. @req UI-162 */
static const char *const s_layer_names[] = { "sys_settings", "sys_nav", "sys_overlay", "sys_gesture", "sys_console", "sys_fps" };

/* What the renderer needs from the panel once the display is up. */
static void lumilang_hooks(void)
{
    lumilang_layers_name(s_layer_names, sizeof s_layer_names / sizeof s_layer_names[0]);
    lumilang_on_event(on_event);
#if PANEL_PYTHON
    lumilang_python_up();   /* @req PLG-102 */
#endif
    lumilang_icons_set(&icons_compiled);
    panel_globals_init(NULL);
    theme_for_glass();
    panel_theme_start();   /* @req UI-194 */
}

/* A system verb never carries a value a plugin should see; it is routed as
 * a plain verb, since the renderer calls only one of the two. @req PLG-92 */
static void on_emit_value(const char *verb, const char *from, double value)
{
    if (!verb) return;
    if (!strncmp(verb, "sys.", 4)) {
        if (ui_settings_value(verb, value)) say_verb(verb);   /* @req UI-120 */
        else on_emit(verb, from);
        return;
    }
    say_verb(verb);
    plug_dispatch_value(verb, from, value);
}

/* A field's text goes to the plugin and nowhere else: @@VERB says the verb, never the text. @req UI-106 */
static void on_emit_text(const char *verb, const char *from, const char *text, bool secret)
{
    if (ui_wifi_text(verb, text)) return;   /* no @@VERB: the text is a secret */
    if (ui_server_verb(verb, text)) return;   /* @req PROV-2 */
    if (ui_settings_text(verb, text)) return;   /* @req UI-115 */
    if (display_options_text(verb, text)) return;   /* @req UI-119 */
    if (!verb || !strncmp(verb, "sys.", 4)) return;   /* any other system verb takes no text from a document */
    say_verb(verb);
    plug_dispatch_text(verb, from, text, secret);
}

/* The e-paper panels are 1-bit, so mono: two inks, 1 bpp faces (UI-96), every
 * role snapped and no ambient kind for a refresh that holds BUSY for seconds
 * (HW-23), on white paper (UI-97); a colour e-paper adds its ink (UI-102). @req UI-35 @req UI-96 @req UI-97 */
static void theme_for_glass(void)
{
    if (panel_display_is_epd()) lumilang_theme_for_paper(panel_display_epd_palette());
}

/* Every verb this panel dispatches, said once as @@VERB: a scenario asserts
 * that waking a sleeping panel dispatched nothing. @req UI-13 */
static void say_verb(const char *verb)
{
    char said[96];
    lumilang_json_escape(said, sizeof(said), verb ? verb : "");
    printf("@@VERB {\"v\":\"%s\"}\n", said);
    fflush(stdout);
}

static void on_emit(const char *verb, const char *from)
{
    (void) from;
    /* `sys.` is the runtime's, everywhere. @req UI-3
     *
     * The verb says where an emit goes; verb_admitted() above has already
     * dropped one that did not come from this panel's own screens (SEC-20). */
    say_verb(verb);

    if (verb && !strncmp(verb, "sys.", 4)) {
        /* The bar first, so a choice made on the transient bar retracts it
         * before it is acted on; then the display test's and the sheet's own
         * verbs; then the three navigation verbs, which go where the gestures go. */
        if (navbar_event(verb) || display_test_event(verb) || display_options_event(verb) || panel_touch_test_event(verb) ||
            own_screen_event(verb) || panel_gesture_verb(verb)) {
            return;
        }
#if PANEL_HOST_VERBS
        if (panel_host_verb(verb)) return;
#endif
        ESP_LOGW(TAG, "system verb %s has no handler", verb);
        return;
    }
    plug_dispatch(verb);
}

/* Which navigation the person chose, applied. The mode is a preference in
 * NVS (panel_config.c); the shape is the panel's; the bar is what the two
 * make together. */
static void apply_nav(void)
{
    char mode[8];
    panel_pref_nav_load(mode, sizeof(mode));
    if (panel_keys_navigate()) strlcpy(mode, "buttons", sizeof(mode));   /* @req UI-100: a keypad reaches the bar by focus */
    navbar_apply(navbar_mode_from(mode), !strcmp(lumilang_screen().shape, "round"));
}

/* The debug FPS chart overlay's on/off choice, the same shape as apply_nav()
 * above: a preference in NVS, applied to the widget that draws it.
 * @req UI-33 */
static void apply_fps_overlay(void)
{
    bool on;
    panel_pref_fps_load(&on);
    fps_overlay_set_enabled(on);
}

/* Every device preference lvgl_task() applies once, right after the
 * escapes and the insets, on both boot paths - one call site each so
 * neither grows past complexcheck's own gate. */
static void apply_boot_prefs(void)
{
    apply_nav();
    apply_fps_overlay();
    panel_backlight_boot();   /* @req UI-120: the stored level is on before the first frame is */
}

/* Shown when a set contains no app plugin at all.
 *
 * Two situations reach this view and only one of them is meant. A library-only
 * set is a legitimate thing to compose and must not look like a crash; an
 * image nobody composed at all - a plain `idf.py build` of panel/, which links
 * plug_empty.c - is what #51 found on the flashing page, and for as long as
 * this said "no app plugin" in muted grey it read as a product with an empty
 * home screen rather than as a mistake. Both are the same tree, so the text
 * cannot tell them apart; what it can do is name the situation instead of
 * describing the tree, in the colour the design language keeps for something
 * being wrong. Which image this is, and therefore which of the two situations
 * it is, is on the settings sheet: PLG-5 put the set identifier in the version
 * string exactly so a panel can answer that without being asked. */
static const char *EMPTY_VIEW =
    "{\"lumilang\":1,\"id\":\"empty\",\"root\":{\"type\":\"col\",\"width\":\"fill\","
    "\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\",\"padding\":4,"
    "\"gap\":2,\"children\":["
    "{\"type\":\"label\",\"id\":\"empty_title\",\"text\":\"no apps in this image\","
    "\"class\":\"big\"},"
    "{\"type\":\"label\",\"id\":\"empty_why\",\"width\":\"fill\",\"max-lines\":4,"
    "\"text-overflow\":\"wrap\",\"text-align\":\"center\",\"text\":\"no home "
    "screen and nothing to open: this firmware carries no app plugin. "
    "Settings names the image it is.\",\"class\":\"why\"}]},"
    "\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"warn\"},"
    "\"why\":{\"font\":\"label\",\"color\":\"muted\"}}}";

/* Whether render() last built the app's view: false only after a refusal, since at boot the view can still be on its way
 * while no document is up. */
static bool s_last_plug_render_ok = true;

/* Out of lvgl_task() so the two-part DEV-9 condition costs this function's
 * own complexity budget rather than lvgl_task()'s already-high one. */
static bool nothing_drawn_yet(void)
{
    return (!lumilang_doc_id() || ui_boot_up()) && !s_last_plug_render_ok;
}

/* What a render or a patch made of the view, for plug_render_result(). */
static void render_result(const plug_entry_t *app, esp_err_t err, const lumilang_report_t *rep)
{
    s_last_plug_render_ok = (err == ESP_OK);
    char counts[160];   /* @req PLG-94 */
    int n = snprintf(counts, sizeof(counts), "\"nodes\":%d,\"unknown_types\":%d,"
                     "\"ignored_props\":%d,\"truncated\":%d,\"layers\":%d",
                     rep->nodes, rep->unknown_types, rep->ignored_props, rep->truncated,
                     rep->layers);
    if (rep->err_line && n > 0 && (size_t) n < sizeof(counts))
        snprintf(counts + n, sizeof(counts) - (size_t) n, ",\"line\":%d,\"col\":%d",
                 rep->err_line, rep->err_col);
    plug_set_render_result(err, counts);
    static const plug_entry_t *said_app;   /* the same refusal again is said once: a state may move every second */
    static esp_err_t said_error = ESP_OK;
    if (err != ESP_OK && (app != said_app || err != said_error)) {
        ESP_LOGE(TAG, "%s did not render (%s) at line %d, column %d", app ? app->id : "the empty view",
                 esp_err_to_name(err), rep->err_line, rep->err_col);
    }
    said_app = app;
    said_error = err;
}

/* The one place a view reaches the screen. plug.c calls this on every open,
 * every close and every refresh, so there is exactly one path from a document
 * to a panel and one place for it to be wrong. The document is freed once
 * rendered; the renderer keeps only its parsed tree. @req CAP-5 */
static const plug_entry_t *s_glass_app;   /* whose document lumilang_doc_id() names */
static uint64_t s_glass_id;

static bool on_glass(const plug_entry_t *app)
{
    return app && app == s_glass_app && s_glass_id && lumilang_doc_id() == s_glass_id;
}

static void patch_kept(const plug_entry_t *app, const char *state_json)
{
    lumilang_report_t rep = { 0 };
    render_result(app, lumilang_patch_view(state_json, &rep), &rep);
}

/* The panel's own words where an app's document is not shown, `why` its state. */
static const char *NOTICE_VIEW =
    "{\"lumilang\":1,\"id\":\"notice\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
    "\"justify\":\"center\",\"align\":\"center\",\"padding\":4,\"children\":[{\"type\":\"label\","
    "\"width\":\"fill\",\"max-lines\":4,\"text-overflow\":\"wrap\",\"text-align\":\"center\","
    "\"text\":\"{why}\"}]}}";

static esp_err_t notice(const char *why)
{
    lumilang_report_t rep;
    return lumilang_load_local(NOTICE_VIEW, why, &rep);
}

#if PANEL_SIM
/* @req DEV-21. Instead of the set: nothing could be kept; the health line names the error as nvs_error. */
static const char *NVS_DOWN_VIEW =
    "{\"lumilang\":1,\"id\":\"nvs-down\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"justify\":\"center\","
    "\"align\":\"center\",\"padding\":4,\"gap\":2,\"children\":[{\"type\":\"label\",\"text\":\"settings cannot be stored\",\"class\":\"big\"},"
    "{\"type\":\"label\",\"width\":\"fill\",\"max-lines\":4,\"text-overflow\":\"wrap\",\"text-align\":\"center\",\"class\":\"why\","
    "\"text\":\"NVS did not start, so nothing set here is kept. The log and the health line name the error.\"}]},"
    "\"classes\":{\"why\":{\"font\":\"label\",\"color\":\"muted\"},\"big\":{\"font\":\"title\",\"color\":\"warn\"}}}";
#endif

static uint64_t fnv1a64(const char *text)
{
    return lumilang_fnv64(LUMILANG_FNV64_BASIS, text, strlen(text));
}

#if PANEL_PYTHON
__attribute__((weak)) const char *plug_app_script(const plug_entry_t *app);   /* plug.h */

static const char *script_of(const plug_entry_t *app) { return plug_app_script ? plug_app_script(app) : NULL; }

/* An app whose script alone was mended is another app to the guard. */
static uint64_t with_script(uint64_t id, const plug_entry_t *app)
{
    const char *script = script_of(app);
    return id && script ? lumilang_fnv64(id, script, strlen(script)) : id;
}

/* Before the first frame, so none shows what the script has not set yet. A document loaded again keeps the script it has. @req PLG-130 */
static void start_script(const plug_entry_t *app)
{
    const char *script = script_of(app);
    if (script) lumilang_python_script(script, strlen(script));
}
#endif

/* A document that restarted the panel twice is not put up again (doc_guard.h); any other is armed. @req SEC-22 */
static bool admitted(const plug_entry_t *app, const char *doc)
{
    uint64_t id = doc == plug_view_doc ? plug_doc_fingerprint(plug_view_waiting())
                : doc && doc != plug_view_keep && doc != EMPTY_VIEW ? fnv1a64(doc) : 0;
#if PANEL_PYTHON
    id = with_script(id, app);
#else
    (void) app;
#endif
    if (doc_guard_admit(id)) return true;
    if (doc == plug_view_doc) plug_doc_free(plug_view_take());   /* the tree it handed over */
    notice("{\"why\":\"This screen restarted the panel and is not shown again until a new one arrives.\"}");
    return false;
}

/* A screen there was no memory to build says so for NO_ROOM_MS, then home. The unload frees what the screen
 * held, so the words need no document of their own. Said once until a render succeeds, so a home screen that does
 * not fit either is not tried in a loop. @req DEV-72 */
#define NO_ROOM_MS 4000
static bool s_no_room_said;

static void no_room_end(void)
{
    if (ota_screen_up() || !lumilang_unloaded()) return;   /* an update has the glass, or gave it back already */
    lumilang_resume();
    if (!panel_confirm_showing()) panel_gesture_enable(true);   /* a trial that began since keeps them off */
    panel_home();
}

static void no_room_over(lv_timer_t *timer)
{
    lv_timer_delete(timer);
    no_room_end();
}

void panel_no_room(void)
{
    if (s_no_room_said || lumilang_unloaded() || panel_confirm_showing()) return;   /* a trial's picture stays (HW-73) */
    s_no_room_said = true;
    ESP_LOGE(TAG, "not enough memory: the glass says so, then home");
    ui_settings_hide();
    ui_settings_took_back();   /* else home's view stays held for a pairing screen that is gone (SEC-32) */
    panel_gesture_enable(false);
    lumilang_unload();
    lumilang_unload_notice("Not enough memory to show this");
    s_glass_app = NULL;
    if (!lv_timer_create(no_room_over, NO_ROOM_MS, NULL)) no_room_end();   /* never a notice nothing ends */
}

/* One screen at a time: the app left gives its screen's memory back before the next is asked for. These words take its
 * place, seen only if the next is refused, which puts them back up (DEV-9). @req DEV-72 */
static void leave_screen(const plug_entry_t *next)
{
    if (s_glass_app && next != s_glass_app && notice("{\"why\":\"This screen could not be shown.\"}") == ESP_OK) s_glass_app = NULL;
}

static void render(const plug_entry_t *app, const char *state_json)
{
    /* An update (OTA-14) or a screen the person opened (SEC-32) holds the glass; the app keeps its view till it is back. */
    if (lumilang_unloaded() || ui_settings_handed_off()) return;
    leave_screen(app);
    const char *doc = (app && app->api->view) ? app->api->view() : EMPTY_VIEW;
    if (doc == plug_view_keep && on_glass(app)) {
        patch_kept(app, state_json);
        return;
    }
    lumilang_report_t rep = { 0 };
    if (doc == plug_view_boot) {
        esp_err_t shown = ui_boot_show();   /* @req UI-210 */
        if (!plug_boot_ended()) {
            render_result(app, shown, &rep);
            return;
        }
        doc = app->api->view();   /* the boot screen gave way in this very call: the app shows its own view */
    }
    esp_err_t err = admitted(app, doc) ? lumilang_render_view(doc, state_json, &rep) : ESP_ERR_NOT_ALLOWED;
    if (err == ESP_OK) {
        s_glass_app = app;
        s_glass_id = lumilang_doc_id();
        s_no_room_said = false;
        doc_guard_rendered();
#if PANEL_PYTHON
        start_script(app);
#endif
    }
    render_result(app, err, &rep);
    /* Opening an app: without this the screen left stays up and a second tap does nothing. A document an app on the
     * glass could not take keeps that app's screen, as before (DEV-9). */
    if (err == ESP_ERR_NO_MEM && app && app != s_glass_app) panel_no_room();
}

/* A new state against the app's own document on the glass; view() is asked
 * only when that document is no longer there. @req DEV-3 */
static void patch(const plug_entry_t *app, const char *state_json)
{
    if (on_glass(app)) {
        patch_kept(app, state_json);
    } else {
        render(app, state_json);
    }
}

static bool image_want(size_t i, plug_image_want_t *out)
{
    lumilang_image_want_t w;
    if (!panel_updating() || !lumilang_image_want(i, &w)) return false;   /* a dark panel fetches no picture. @req PLG-194 */
    *out = (plug_image_want_t) { .slot = w.slot, .src = w.src, .w = w.w, .h = w.h };
    return true;
}

static const plug_image_ops_t s_image_ops = {
    .want = image_want, .begin = lumilang_image_begin, .lend = lumilang_image_lend, .put = lumilang_image_put,
    .abandon = lumilang_image_abandon, .unchanged = lumilang_image_unchanged,
};

/* @req PLG-101 - the app in front survives a restart; "!id" until the loop has passed for 20 s with it. */
#define FRONT_HOLD_MS 20000
static const char *s_front;
static pass_hold_t s_front_hold;
static nvs_handle_t s_nvs;   /* opened by boot_open(); a failed open leaves 0, and every call below errors harmlessly */

static void last_put(bool stable, const char *id)
{
    char v[32] = "!";
    if (id) {
        strlcpy(v + 1, id, sizeof v - 1);
        nvs_set_str(s_nvs, "last", v + stable);
    } else {
        nvs_erase_key(s_nvs, "last");
    }
    nvs_commit(s_nvs);
}

/* Runs inside enter(), on whichever task switched apps. */
static void on_front(const char *id)
{
    pass_hold_start(&s_front_hold);
    s_front = id;
    last_put(false, id);
}

static const plug_entry_t *boot_open(void)
{
    char v[32] = "";
    size_t n = sizeof v;
    nvs_open("plug", NVS_READWRITE, &s_nvs);
    if (nvs_get_str(s_nvs, "last", v, &n) != ESP_OK) {
        v[0] = 0;
    }
    return plug_resume(v[0] ? v : NULL, esp_reset_reason());
}

/* The update's screen in a boot that only receives one, else the last app's; false when nothing opened. @req OTA-23 */
static bool first_screen_open(void)
{
    if (!panel_ota_receive_only()) return boot_open() != NULL;
    ota_screen_receive_only();
    return true;
}

/* Else LVGL's unthemed default stays on the glass; a receive-only boot draws its own screen on the next pass. @req DEV-9 */
static void notice_if_nothing_drawn(void)
{
    if (nothing_drawn_yet() && !panel_ota_receive_only()) {
        render(NULL, NULL);
    }
}

/* With no app to open, the screen being left would stay up and could not be closed. @req DEV-9 */
void panel_home(void)
{
    if (!plug_home()) {
        render(NULL, NULL);
    }
}

/* Every app, except in a boot that only receives an update: their RAM is the update's. @req OTA-23 */
static void apps_start(void)
{
    if (!panel_ota_receive_only()) {
        plug_start_all();
        return;
    }
    ESP_LOGW(TAG, "receiving only: no app is started");
#if PANEL_SIM
    if (cap_tcp_up) cap_tcp_up();   /* the bench's link comes up when something asks, and only apps did */
#endif
}

#if PANEL_SIM
/* Out of line: its report stays off lvgl_task's frame. */
static __attribute__((noinline)) void bench_first_screen(void)
{
#ifdef PANEL_CRASH_TEST
    while (panel_nvs_byte_get("crash", "display", 0) == 3) {   /* a first screen that never ends (WDOG display 3) */
        vTaskDelay(portMAX_DELAY);
    }
#endif
    if (panel_nvs_error() != ESP_OK) {
        lumilang_report_t report;
        lumilang_load_local(NVS_DOWN_VIEW, NULL, &report);   /* @req DEV-21: the bench has no setup mode to wait in */
    } else {
        first_screen_open();
        notice_if_nothing_drawn();
    }
}
#endif

#if !PANEL_SIM
/* The frame drawn before the light: LVGL draws on its next timer pass, and until then the glass shows old memory. An e-paper
 * keeps what it shows with no light and each flush is a visible refresh, so it takes its one frame from that pass. @req UI-210 */
static void light_after_frame(void)
{
    if (!panel_display_is_epd()) lumilang_refresh_now();
    panel_display_backlight(true);
}

/* The boot screen lit until the app's view replaces it, or the view that says there is no app. The light comes on after
 * a first screen, so never over LVGL's unthemed default. @req UI-210 */
static void board_first_screen(void)
{
    ui_boot_show();
    if (ui_boot_up()) light_after_frame();
    panel_wdog_tick();   /* the app's screen has a pass's time of its own */
    if (!first_screen_open()) panel_home();
    notice_if_nothing_drawn();
    light_after_frame();
}
#endif

/* How plug.c reaches the renderer: a whole view, or a state against it. */
static void plug_hooks(void)
{
    plug_set_doc_ops(&plug_doc_luminode_ops);
    plug_set_image_ops(&s_image_ops);
    plug_set_render(render);
    plug_set_patch(patch);
    plug_set_glass(on_glass);
    plug_set_builtin(builtin_read);
    plug_set_quiet(panel_quiet_ms);
    plug_set_theme(lumilang_theme_view);
    plug_set_front(on_front);
}

/* The harness walks the set; a person uses the home screen.
 *
 * Outside the guard now. It was inside one because NEXTAPP could only be asked
 * from the bench, which was true of the whole channel and is the thing LAB-13
 * is about: a board that can be driven can be asked to open the next app, and
 * an image where that verb exists but its implementation does not is an image
 * that answers a command by failing to link. @req LAB-13 */
void app_show_next(void)
{
    plug_next_app();
}

#if PANEL_SIM
static uint32_t lvgl_tick_cb(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}
#endif

static volatile bool s_net_up;
static bool s_watching;

static void on_wifi(bool connected)
{
    s_net_up = connected;
    if (!connected) {
        return;
    }
    /* A nudge, not the trigger. panel_time_sync() is idempotent and the
     * application already made this call at boot - which is the point: the
     * time request used to happen here and only here, so a board whose link
     * is not Wi-Fi got an address and never asked, and the bench, where this
     * whole callback is compiled out, never asked at all. It is kept because
     * an association is a real change in this panel's ability to reach a
     * server, and an image whose boot-time attempt was refused by a stack
     * that was not up yet gets a second chance from it. */
    panel_time_sync();

    /* Started on the first connection and never again: the watch task handles
     * losing the network by itself, and a second one would double the polling
     * every time a router hiccups. */
    if (!s_watching) {
        s_watching = true;
        panel_ota_watch_start();
        ESP_LOGI(TAG, "%s: %u bytes of its stack never used", pcTaskGetName(NULL), (unsigned) uxTaskGetStackHighWaterMark(NULL));
    }
}

/* The probe booted this image: a USB install with a person present, not an update pushed over the air. screen_confirm_boot() erases the
 * probe's mark, so it is read first; the image is kept at its first frame (lvgl_task), so no restart of the panel's own rolls it back. @req OTA-20 */
static bool s_handover;

static confirm_boot_t boot_trial(void)
{
    s_handover = panel_nvs_byte_get("setuprvt", "fresh", 0) != 0 && panel_ota_unconfirmed();
    return screen_confirm_boot();
}

/* Each pass of the loop, once it has drawn: what went up settles, a handover is kept (a sleeper confirms for itself), and a stable run clears the crash count. @req OTA-20 @req OTA-21 */
static void image_step(void)
{
    static int64_t first_us;
    static bool stable;
    uint32_t now_ms = (uint32_t) (esp_timer_get_time() / 1000);
    if (!first_us) {
        first_us = esp_timer_get_time();
        panel_boot_done();
    }
    doc_guard_passed(now_ms);
    if (pass_hold_over(&s_front_hold, now_ms, FRONT_HOLD_MS) && s_front) last_put(true, s_front);
    if (ota_handover_keeps(s_handover, power_confirm_deferred(), !panel_display_dark())) {
        s_handover = false;
        panel_ota_keep_handover();
    }
    if (!stable && esp_timer_get_time() - first_us >= (int64_t) OTA_STABLE_MS * 1000) {
        stable = true;
        panel_ota_ran_stable();
    }
}

#if PANEL_SIM
/* The bench has no Wi-Fi event: its connection reaches on_wifi through the default event loop, on that task's stack, as a board's does. @req OTA-22 */
ESP_EVENT_DEFINE_BASE(BENCH_CONNECTION_EVENT);

static void on_bench_connection(void *argument, esp_event_base_t base, int32_t id, void *data)
{
    on_wifi(true);
}

/* True when the bench follows a channel it was given and the event loop delivers its connection. */
static bool bench_connection_start(void)
{
    if (!panel_ota_follows_named()) return false;
    esp_err_t loop = esp_event_loop_create_default();   /* cap_tcp may have made it */
    return (loop == ESP_OK || loop == ESP_ERR_INVALID_STATE)
        && esp_event_handler_register(BENCH_CONNECTION_EVENT, ESP_EVENT_ANY_ID, on_bench_connection, NULL) == ESP_OK;
}

static void bench_connection_post(void)
{
    static bool posted;
    if (!posted) posted = esp_event_post(BENCH_CONNECTION_EVENT, 0, NULL, 0, 0) == ESP_OK;
}
#endif

/* One look at an image on probation; true once nothing is left to decide. @req OTA-4 */
static bool probation_step(uint32_t loop_ms)
{
    if (!panel_ota_unconfirmed()) return true;   /* kept at its first frame, or by a verdict or setup */
    static bool said;
    ota_probation_t verdict = ota_probation_verdict(loop_ms, panel_wifi_have_creds(), panel_ota_origin_answered(), panel_broker_session_seen(),
                                                    !panel_display_dark());
    if (verdict == OTA_PROBATION_CONFIRM) {
        panel_ota_confirm();
    } else if (verdict == OTA_PROBATION_ROLL_BACK) {
        if (panel_ota_unconfirmed()) panel_ota_rollback();   /* setup may have confirmed it meanwhile */
    } else {
        if (loop_ms >= OTA_PROBATION_MINIMUM_MS && !said) {
            said = true;
            ESP_LOGW(TAG, "this image has not reached its update origin yet: it rolls back in %u s unless it does",
                     (unsigned) ((OTA_PROBATION_DEADLINE_MS - loop_ms) / 1000));
        }
        return false;
    }
    return true;
}

/* LVGL wants one thread and only one. Everything that touches a widget runs
 * here; everything else leaves a value behind for a timer to pick up. */
static void lvgl_task(void *arg)
{
    panel_boot_draws();   /* @req DEV-27: the first screen is watched like every later pass */
#if PANEL_SIM
    /* The bench boots straight into the set. Provisioning screens want a radio
     * and a person standing at the glass, and the emulator models neither. */
    /* The pointer is wrapped before anything is drawn on it, so there is no
     * window in which a screen is up and the escapes are not. @req UI-3 */
    panel_gesture_start(lv_display_get_horizontal_resolution(NULL),
                        lv_display_get_vertical_resolution(NULL),
                        lumilang_screen().dpi, !strcmp(lumilang_screen().shape, "round"));
    LUMILANG_SCREEN_SET(safe_inset, panel_gesture_inset());
    apply_boot_prefs();

    ui_boot_show();   /* @req UI-210 */
    bench_first_screen();

    /* On once there is something on the glass. An image with no set still
     * gets them: back and home say "already home", and settings is the one
     * screen an uncomposed panel genuinely has. */
    panel_gesture_enable(true);

    /* The harness's boot-complete marker, and protocol rather than
     * diagnostics: anything the host parses goes through printf, because a log
     * level is a knob an operator turns and a marker that disappears when they
     * turn it down is a marker the harness cannot rely on. */
    printf("@@READY\n");
    fflush(stdout);
#else
    /* The escapes and the insets come up before the first screen does, not
     * after it.
     *
     * This block used to sit below, after a provisioning screen had already
     * been rendered, and it cost nothing while that screen lasted zero
     * frames. It costs something now. The screen's safe inset is what keeps a
     * document off the curve of a round panel, and a screen built before the
     * inset is known is built to the bounding box: on a 466x466 round panel
     * the picker's first frame put "Not now" at 239,406, with its far corner
     * outside the glass, and the re-render that follows the first scan moved
     * it to 239,382. Correct a second and a half later is not the same as
     * correct, and a target that moves once while somebody is aiming at it is
     * worse than either position. Same order as the bench above, and for the
     * reason the bench gives - there is no window in which a screen is up and
     * the escapes are not. @req UI-3 */
    panel_gesture_start(lv_display_get_horizontal_resolution(NULL),
                        lv_display_get_vertical_resolution(NULL),
                        lumilang_screen().dpi, !strcmp(lumilang_screen().shape, "round"));
    LUMILANG_SCREEN_SET(safe_inset, panel_gesture_inset());
    apply_boot_prefs();

    /* Stored credentials or not, the panel opens on its home app: the picker is for Settings to ask for. @req PROV-1 @req UI-213 */
    ESP_LOGI(TAG, "first screen: %s", boot_screen_choose(true, panel_wifi_have_creds()) == BOOT_CONNECT
                                          ? "home app, connecting" : "home app, offline");
    board_first_screen();

    panel_gesture_enable(true);
#endif

    /* An update is kept once its origin answers or a broker session is accepted (an address is not reachability), else rolled back at the deadline. @req OTA-4 @req OTA-20 */
    bool settled = !panel_ota_unconfirmed();
    int64_t loop_start_us = esp_timer_get_time();
#if PANEL_SIM
    bool bench_follows = bench_connection_start();   /* the bench has no Wi-Fi event: it watches a channel it was given */
#endif
    for (;;) {
#if PANEL_SIM
        if (bench_follows && !s_watching && panel_wifi_is_connected()) {
            bench_connection_post();
        }
#endif
        panel_wdog_tick();
        uint32_t wait = lv_timer_handler();
        image_step();
        /* The active plugin's chance to notice work that finished on another
         * task. On the UI thread by construction, which is the whole point. */
        plug_tick();
        /* Gestures are recognised inside lv_timer_handler(), on the pointer's
         * read callback; this is where what they decided is drawn and acted
         * on. Acting from the callback would mean loading a screen part-way
         * through LVGL's own input processing, which deletes widgets the call
         * stack above is still holding. @req UI-3 */
        panel_gesture_service();
        /* The deferred half of the channel, TREE, SCROLLTO and NEXTAPP, and the NET-3 console strip. @req LAB-13 */
        ctrl_service();
        panel_globals_service();
        ota_screen_service();
        ui_server_service();
        ui_boot_service();
        power_service(s_net_up || !panel_wifi_have_creds());   /* @req PWR-1: does not return when it sleeps */
#if PANEL_SIM
        /* 10 ms: a synthesised 120 ms tap must outlive two LVGL input reads; touch boards are already <=10 (UI-3). */
        if (wait > 10) {
            wait = 10;
        }
#else
        if (wait > 100) {
            wait = 100;
        }
#endif
        vTaskDelay(pdMS_TO_TICKS(wait ? wait : 5));
        if (settled || ota_wake_decides(power_confirm_deferred(), !panel_display_dark())) {
            continue;
        }
        settled = probation_step((uint32_t) ((esp_timer_get_time() - loop_start_us) / 1000));
    }
}

/* The display timeout, started from the preference and from the board.
 * @req UI-13
 *
 * Both halves come from somewhere a person can change: how long is a
 * preference in NVS, and what "off" costs this panel is a property of the
 * board - the light going out on a backlit LCD, nothing but the updates
 * stopping on a panel that holds its image without power. Neither is a
 * constant in this file, which is the whole point of the requirement: a
 * timeout written as "turn the backlight off" is a timeout that does nothing
 * on half the fleet.
 *
 * Started here rather than in lvgl_task() because it decides nothing that
 * needs a screen; the first transition it can cause is a minute of virtual or
 * real time later, in the service pass. */
static void panel_idle_begin(const panel_config_t *c)
{
    int dim_s = 0, off_s = 0;
    panel_pref_timeout_load(&dim_s, &off_s);
    panel_idle_start((uint32_t) dim_s * 1000, (uint32_t) off_s * 1000,
                     panel_darkens(c) || board_io_backlight_emissive(board_io_panel_kind(c->controller)));   /* @req HW-198 */
}

#if PANEL_SIM
/* The bench's density, shape and idle timer: board.h's geometry, or a board target's (HW-32). */
static void bench_density(void)
{
    static panel_config_t bench = {
        .width = BOARD_LCD_H_RES,
        .height = BOARD_LCD_V_RES,
        .diagonal_mm = BOARD_DIAGONAL_MM,
        .width_mm = BOARD_WIDTH_MM,
        .height_mm = BOARD_WIDTH_MM * BOARD_LCD_V_RES / BOARD_LCD_H_RES,
        .shape = "",
        /* No backlight pin: slot 0 of a zeroed pin map is GPIO 0, and panel_darkens() would believe it. */
        .sig = { -1, -1, -1, -1, -1, -1, -1 },
    };
    if (BOARD_SHAPE_ROUND) {
        strlcpy(bench.shape, "round", sizeof(bench.shape));
        LUMILANG_SCREEN_SET(shape, panel_shape(&bench));
    }
    LUMILANG_SCREEN_SET(dpi, panel_dpi(&bench));
    panel_idle_begin(&bench);
}
#endif

#if !PANEL_SIM
/* The console comes up before the panel does, and says who this board is before anything is driven: a page holding a
 * configuration has to know which board answered before it sends a pin map to it. @req WEB-3 */
static void console_up(const panel_config_t *config)
{
    display_options_boot(boot_trial());   /* @req HW-73 @req UI-119: a trial counts this boot or reverts; dtest/resume read */
    panel_config_report(config);
    if (!config->unset_why) {
        power_boot(config);   /* @req PWR-1: why the panel woke, before anything is driven */
    }
    panel_setup_start(config);
    panel_setup_announce(config);
}

static const panel_boot_steps_t BOOT_STEPS = {
    panel_config_load, console_up, panel_setup_wait, panel_display_start, panel_wifi_coprocessor,   /* @req HW-88: before any plugin reaches for the network */
    panel_outputs_boot, panel_display_none,
};
#endif

#if !PANEL_SIM
/* @req HW-95. The density of the pixels LVGL draws: a corrected panel's pixels are square on them. */
static int drawn_dpi(panel_config_t *config)
{
    int glass_rows = config->height, glass_columns = config->width;
    const pixel_fix_frame_t *frame = panel_rotation_frame();
    config->height = frame->rows_drawn ? frame->rows_drawn : glass_rows;
    config->width = frame->columns_drawn ? frame->columns_drawn : glass_columns;
    int dpi = panel_dpi(config);
    config->height = glass_rows;
    config->width = glass_columns;
    return dpi;
}
#endif

#if PANEL_SIM
/* A test build stores what its display does at the next starts: 1 fails, 2 never returns; 3 is bench_first_screen()'s (WDOG display). */
static esp_err_t bench_display_start(const panel_config_t *config)
{
    (void) config;
#ifdef PANEL_CRASH_TEST
    int fault = panel_nvs_byte_get("crash", "display", 0);
    while (fault == 2) {
        vTaskDelay(portMAX_DELAY);
    }
    if (fault) {
        return ESP_FAIL;
    }
#endif
    lv_display_t *display = NULL;
    esp_err_t err = board_display_init(&display);
    return err == ESP_OK ? board_touch_init() : err;
}

static void bench_display_none(const panel_config_t *config)
{
    (void) config;
    if (!lv_display_get_default()) {
        lv_display_create(BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    }
}
#endif

/* Counted by panel_display_boot(): without memory for the task, the start that leaves the display out has more. */
static void display_task_start(void)
{
    /* 8192 -> 12288 (@req UI-15): a virtualised `each` container rebuilds
     * its realised window from inside LVGL's own scroll-event dispatch - a
     * live drag, not just the deterministic render --scroll path - which is
     * deeper on this task's stack than a render ever was. Measured on the
     * QEMU C3 target: 8192 overflowed within the first live scroll of a
     * document with one virtualised list, taking the panel down in a reboot
     * loop; 12288 held through repeated drags to both ends of the same
     * list. */
    if (xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12288, NULL, 5, (TaskHandle_t *) &panel_lvgl_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the display task: the largest free block is %u bytes",
                 (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!panel_display_dark()) panel_boot_failed("no memory for the display task");
        if (!panel_ota_unconfirmed()) panel_boot_done();   /* no pass will end the start guard; an image on probation is left to it */
    }
}

void app_main(void)
{
    /* Before anything else allocates, in a build that asked for it. Compiles
     * to nothing in every other build - ctrl_channel.h says why the position
     * matters and what is still outside the window. @req MEA-2 */
    ctrl_heaptrace_boot();
    crash_report_init(), doc_guard_boot(), panel_ota_receive_only();   /* @req DEV-21 @req SEC-22 @req OTA-23: read before a second task can */
    panel_nvs_start(), panel_ota_crash_boot();   /* @req DEV-21: before anything reads NVS; a failure leaves the panel running. @req OTA-21 */

#if PANEL_SIM
    /* The bench target. There is no probe, no pin map and nobody at a console
     * holding one: the machine's panel is a fixed virtual framebuffer, so the
     * whole configuration handshake below is not merely skipped but absent -
     * there is no hardware here it could be describing. */
    display_options_boot(boot_trial());   /* @req HW-73 @req UI-119: a trial counts this boot or reverts; dtest/resume read */

    lv_init();
    lv_tick_set_cb(lvgl_tick_cb);

    panel_display_boot(bench_display_start, bench_display_none, NULL);
#else
    panel_config_t cfg;
    if (!panel_boot_board(&BOOT_STEPS, &cfg)) {
        return;
    }
#endif

    /* A no-op call in every build but one - see pluginfs_esp_selftest.h.
     * @req PLG-44 */
    pluginfs_esp_selftest_run();
    image_decode_selftest_run();   /* @req HW-185: inline no-op unless PANEL_JPEG_SELFTEST */

    /* What this image is, and which set it is. PLG-5 puts the set identifier
     * in the version string, so a panel can say what it is running without
     * being asked and the store can tell whether it is current; OTA-5 puts
     * the build after it, so this line names the commit - or says it is a
     * hand build, which is the one that holds. @req OTA-5 */
    const esp_app_desc_t *d = esp_app_get_description();
    ESP_LOGI(TAG, "image %s, plugin set %s%s", d->version, g_plug_set_id,
             store_url_dev_build(d->version) ? " - a hand build, holding against the store" : "");

    /* Density before the first render: a view built at the wrong scale stays on screen. */
#if PANEL_SIM
    bench_density();
#else
    LUMILANG_SCREEN_SET(dpi, drawn_dpi(&cfg));
    panel_idle_begin(&cfg);
    panel_keys_start(&cfg);   /* @req HW-33 */
#endif

    lumilang_hooks();
    lumilang_redraw();   /* the first frame paints the ground: nothing else draws before the first document */
    plug_hooks();

    /* The control channel, on every backend, before the LVGL task exists.
     *
     * Before, because it wraps the pointer and has to sit *inside*
     * panel_gesture.c's wrapper, which is installed at the top of lvgl_task:
     * a synthesised swipe the gesture recogniser cannot see would test the
     * network rather than the recogniser. It opens no wire - see
     * ctrl_channel.h - so this costs a board two esp_timers and a read
     * callback, and gives it something for a composed transport to feed.
     * @req LAB-13 */
    ESP_ERROR_CHECK(ctrl_init());

#if PANEL_SIM
    /* And the bench's way into it. After ctrl_init(), not before: the reader
     * feeds the parser, and a command that arrived while the tap timer did not
     * yet exist would be answered by a null timer handle. */
    ESP_ERROR_CHECK(sim_control_init());
#endif

    /* Hand the store to the capability that publishes it, if this image was
     * composed with one.
     *
     * Weak, so an image whose set asked for no store simply has no symbol here
     * and skips the call - which is the same shape as the rest of the
     * capability system: what a set did not ask for is not in its image. */
    if (cap_store_provide) {
        cap_store_provide(panel_store_origin, panel_store_channel,
                          panel_store_set, panel_store_follow);
    }

    /* And the clock, the same way and for the same reason. Before
     * plug_start_all(), so a plugin that asks the time in init() is asking a
     * capability that already has one behind it. */
    panel_time_publish();

    /* Ask the network what time it is, here, once, on every board and on the
     * bench.
     *
     * This line is outside every `#if` on purpose and that is the change.
     * The request used to be made from on_wifi(), which is reached only
     * through panel_wifi_start() below, which is inside `#if !PANEL_SIM` - so
     * the clock was a function of associating to Wi-Fi rather than of having
     * a route. A board with any other kind of link never asked; the emulator,
     * which always has a route and never has Wi-Fi, never asked at all. lwIP's
     * SNTP client already retries on a bounded backoff, so it does not need
     * the network to exist yet, and panel_time.c says so at length. */
    panel_time_sync();

    /* The debug log sink and dn/ota trigger, if built with a broker; outside every `#if`, like
     * panel_time_sync(): esp-mqtt backs off on its own, and gating it on Wi-Fi left every
     * non-Wi-Fi board without it. */
    panel_mqtt_log_start();
    panel_chain_boot();   /* after the log sink, so the loader's outcome reaches up/log. @req OTA-11 */

    panel_plug_req_publish(); panel_plug_install_start();   /* the board's plugin storage: @req PLG-77 @req PLG-107 */
    apps_start();
    panel_lumip_start();   /* @req HW-37 @req HW-39 */
    panel_confirm_start();   /* @req HW-73: the board-settings test, on this task's timers */

    display_task_start();

#if !PANEL_SIM
    /* After the UI, so the first connection callback has something to draw on. Absent on the bench: the QEMU
     * fork has no Wi-Fi, and esp_wifi_init() aborts there rather than failing; cap_tcp reaches its OpenCores MAC. */
    panel_wifi_start(on_wifi);
#endif
}
