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

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_icons.h"
#include "lumilang_assets.h"
#include "lumilang_theme.h"
#include "images/icons_compiled.h"
#include "panel.h"
#include "board_io_orient.h"
#include "screen_confirm.h"
#include "store_url.h"
#include "navbar.h"
#include "panel_gesture.h"
#include "panel_plug_req.h"
#include "panel_globals.h"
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
#include "ctrl_channel.h"

#include "app.h"
#include "pluginfs_esp_selftest.h"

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

/* ------------------------------------------------------------- the plugins
 *
 * panel/ is the application a composed set is built into, which it became by
 * absorbing plugin-host/ rather than by growing a second main. The runtime is
 * the same one: a table the composer generated, walked by plug.c, with no
 * plugin name anywhere in this file. What panel adds is everything a plugin
 * set could not reach before - a real board, Wi-Fi, the OTA path, and the
 * store that points it at a different set.
 */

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

static bool verb_admitted(const lumilang_event_t *event)
{
    if (event->local || !event->verb || strncmp(event->verb, "sys.", 4)) return true;
    s_verbs_dropped++;
    ESP_LOGW(TAG, "dropped '%s' from %s: only this panel's own screens send it (%u dropped)", event->verb,
             event->from ? event->from : "?", s_verbs_dropped);
    char said[96];
    lumilang_json_escape(said, sizeof(said), event->verb);
    printf("@@VERBDROP {\"v\":\"%s\",\"n\":%u}\n", said, s_verbs_dropped);
    fflush(stdout);
    return false;
}

static void on_event(const lumilang_event_t *event)
{
    if (!verb_admitted(event)) return;
    if (event->kind == LUMILANG_EVENT_VALUE) on_emit_value(event->verb, event->from, event->value);
    else if (event->kind == LUMILANG_EVENT_TEXT) on_emit_text(event->verb, event->from, event->text, event->secret);
    else on_emit(event->verb, event->from);
}

/* What the renderer needs from the panel once the display is up. */
static void lumilang_hooks(void)
{
    lumilang_on_event(on_event);
#if PANEL_PYTHON
    lumilang_python_up();   /* @req PLG-102 */
#endif
    lumilang_icons_set(&icons_compiled);
    panel_globals_init(NULL);
    theme_for_glass();
}

/* A system verb never carries a value a plugin should see; it is routed as
 * a plain verb, since the renderer calls only one of the two. @req PLG-92 */
static void on_emit_value(const char *verb, const char *from, double value)
{
    if (!verb) return;
    if (!strncmp(verb, "sys.", 4)) {
        on_emit(verb, from);
        return;
    }
    say_verb(verb);
    plug_dispatch_value(verb, from, value);
}

/* A field's text goes to the plugin and nowhere else: @@VERB says the verb, never the text. @req UI-106 */
static void on_emit_text(const char *verb, const char *from, const char *text, bool secret)
{
    if (!verb || !strncmp(verb, "sys.", 4)) return;   /* a system verb takes no text from a document */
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
         * before it is acted on; then the sheet's own verbs; then the three
         * navigation verbs, which go where the gestures go. */
        if (navbar_event(verb) || ui_settings_event(verb) ||
            ui_lock_event(verb) || ui_clock_event(verb) ||
            ui_wifi_event(verb) || panel_gesture_verb(verb)) {
            return;
        }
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
    "{\"type\":\"label\",\"id\":\"empty_why\",\"width\":\"fill\",\"max_lines\":4,"
    "\"text_overflow\":\"wrap\",\"text_align\":\"center\",\"text\":\"no home "
    "screen and nothing to open: this firmware carries no app plugin. "
    "Settings names the image it is.\",\"class\":\"why\"}]},"
    "\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"warn\"},"
    "\"why\":{\"font\":\"label\",\"color\":\"muted\"}}}";

/* Whether render() last actually built a screen - lumilang.h's own contract
 * for app_main()'s DEV-9 check below: comparing lv_screen_active() to a
 * saved pointer is only valid across one lumilang_load() call, and this path
 * makes two (ui_wifi_show()/ui_lock_show(), then plug_home()); the second
 * screen can reuse the first's just-freed address, which v9.6.0's changed
 * struct sizes made this boot sequence start doing. Starts true so the
 * pointer check alone still governs the wifi/lock-only path, where one call
 * is all there is. */
static bool s_last_plug_render_ok = true;

/* Out of lvgl_task() so the two-part DEV-9 condition costs this function's
 * own complexity budget rather than lvgl_task()'s already-high one. */
static bool nothing_drawn_yet(lv_obj_t *before)
{
    return lv_screen_active() == before && !s_last_plug_render_ok;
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
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s did not render (%s) at line %d, column %d", app ? app->id : "the empty view",
                 esp_err_to_name(err), rep->err_line, rep->err_col);
    }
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

/* What a barred document gets instead of the glass: the panel's own words, and the tree it handed over freed. */
static const char *BARRED_VIEW =
    "{\"lumilang\":1,\"id\":\"barred\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
    "\"justify\":\"center\",\"align\":\"center\",\"padding\":4,\"children\":[{\"type\":\"label\","
    "\"width\":\"fill\",\"max_lines\":4,\"text_overflow\":\"wrap\",\"text_align\":\"center\","
    "\"text\":\"This screen restarted the panel and is not shown again until a new one arrives.\"}]}}";

static uint64_t fnv1a64(const char *text)
{
    uint64_t h = 1469598103934665603ULL;
    while (*text) h = (h ^ (unsigned char) *text++) * 1099511628211ULL;
    return h;
}

/* A document that restarted the panel twice is not put up again (doc_guard.h); any other is armed. @req SEC-22 */
static bool admitted(const char *doc)
{
    uint64_t id = doc == plug_view_doc ? plug_doc_fingerprint(plug_view_waiting())
                : doc && doc != plug_view_keep && doc != EMPTY_VIEW ? fnv1a64(doc) : 0;
    if (doc_guard_admit(id)) return true;
    if (doc == plug_view_doc) plug_doc_free(plug_view_take());
    lumilang_report_t rep;
    lumilang_load_local(BARRED_VIEW, NULL, &rep);
    return false;
}

static void render(const plug_entry_t *app, const char *state_json)
{
    if (lumilang_unloaded()) return;   /* an update holds the glass; the app keeps its view till restore (OTA-14) */
    const char *doc = (app && app->api->view) ? app->api->view() : EMPTY_VIEW;
    if (doc == plug_view_keep && on_glass(app)) {
        patch_kept(app, state_json);
        return;
    }
    lumilang_report_t rep = { 0 };
    esp_err_t err = admitted(doc) ? lumilang_render_view(doc, state_json, &rep) : ESP_ERR_NOT_ALLOWED;
    if (err == ESP_OK) {
        s_glass_app = app;
        s_glass_id = lumilang_doc_id();
        doc_guard_rendered();
    }
    render_result(app, err, &rep);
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
    if (!lumilang_image_want(i, &w)) return false;
    *out = (plug_image_want_t) { .slot = w.slot, .src = w.src, .w = w.w, .h = w.h, .full = w.full };
    return true;
}

static const plug_image_ops_t s_image_ops = {
    .want = image_want, .begin = lumilang_image_begin, .lend = lumilang_image_lend, .put = lumilang_image_put,
    .abandon = lumilang_image_abandon,
};

/* @req PLG-101 - the app in front survives a restart; "!id" until it has held the screen 20 s. */
static const char *s_front;
static esp_timer_handle_t s_stable;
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

static void stable_cb(void *arg)
{
    last_put(true, s_front);
}

/* Runs inside enter(), on whichever task switched apps. */
static void on_front(const char *id)
{
    const esp_timer_create_args_t a = { .callback = stable_cb };
    if (!s_stable) {
        esp_timer_create(&a, &s_stable);
    }
    esp_timer_stop(s_stable);
    s_front = id;
    last_put(false, id);
    if (id) {
        esp_timer_start_once(s_stable, 20 * 1000000);
    }
}

static const plug_entry_t *boot_open(void)
{
    char v[32] = "";
    size_t n = sizeof v;
    nvs_open("plug", NVS_READWRITE, &s_nvs);
    if (nvs_get_str(s_nvs, "last", v, &n) != ESP_OK) {
        v[0] = 0;
    }
    esp_reset_reason_t r = esp_reset_reason();
    bool fault = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT;
    return plug_resume(v[0] ? v : NULL, fault, r == ESP_RST_SW);
}

/* How plug.c reaches the renderer: a whole view, or a state against it. */
static void plug_hooks(void)
{
    plug_set_doc_ops(&plug_doc_luminode_ops);
    plug_set_image_ops(&s_image_ops);
    plug_set_render(render);
    plug_set_patch(patch);
    plug_set_glass(on_glass);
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

void panel_ota_confirm(void);

static volatile bool s_net_up;
static bool s_watching;

void ui_ota_progress(int pct, const char *state);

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
        panel_ota_watch_start(ui_ota_progress);
    }
}

/* The escapes, the strips and the saved preferences, before anything is drawn. @req UI-3 */
static void gestures_start(void)
{
    panel_gesture_start(lv_indev_get_next(NULL), lv_display_get_horizontal_resolution(NULL),
                        lv_display_get_vertical_resolution(NULL), lumilang_dpi_x(), lumilang_dpi_y(),
                        !strcmp(lumilang_screen().shape, "round"));
    LUMILANG_SCREEN_SET(safe_inset, panel_gesture_inset());
    apply_boot_prefs();
}

/* LVGL wants one thread and only one. Everything that touches a widget runs
 * here; everything else leaves a value behind for a timer to pick up. */
static void lvgl_task(void *arg)
{
#if PANEL_SIM
    /* The bench boots straight into the set. Provisioning screens want a radio
     * and a person standing at the glass, and the emulator models neither -
     * showing a lock screen no key can open would just be scenery. */
    /* The pointer is wrapped before anything is drawn on it, so there is no
     * window in which a screen is up and the escapes are not. @req UI-3 */
    gestures_start();

    if (!boot_open()) {
        /* No app to hand the screen to: a set of libraries only, or an image
         * nobody composed a set into. Neither may leave the glass blank
         * (DEV-9), so the view that says so goes up; on the bench there is no
         * provisioning UI under it. */
        render(NULL, NULL);
    }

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
    gestures_start();

    /* A board with no credentials comes up on the screen that fixes that.
     * Reading NVS rather than waiting for the radio is what lets this be
     * decided here, before panel_wifi_start() has been called - and it is the
     * same question that decides whether the access point goes up, so the two
     * routes cannot disagree about whether this board is provisioned.
     * @req PROV-1 */
    bool provisioned = panel_wifi_have_creds();
    lv_obj_t *before = lv_screen_active();
    if (provisioned) {
        ui_lock_show();
    } else {
        ui_wifi_show();
    }
    panel_display_backlight(true);

    /* The set owns the screen once this board is a panel, and not before.
     *
     * A board with credentials is one, so plug_home() takes the glass on its
     * way to the app's view. Drawing the lock screen first is still worth the
     * render: plug_home() answers a set with no app by returning without
     * rendering anything, and what is then left on the glass is the time, the
     * network and the image rather than the empty view's "no app plugin". It
     * is safe to leave for a reason it was not before - nothing here holds a
     * pointer into it, and if it is replaced it is re-rendered from state.
     *
     * A board without credentials is not a panel yet, and that is what this
     * file used to lose in the next line. plug_home() was called
     * unconditionally, in the same breath as ui_wifi_show() and with no pump
     * between them, and lumilang_load() deletes the screen it replaces - so
     * the network picker was on the glass for zero frames and what a person
     * actually saw was the set's home screen. That is the opposite of the
     * paragraph above and of what PROV-1 asks for. The set is started either
     * way, because plug_start_all() ran in app_main(); it simply does not get
     * the screen until this board has somewhere to connect, or until the
     * person says so - "Not now" on the picker goes to the lock screen, and
     * back or home from here reach the set through panel_gesture.c exactly as
     * they would from anywhere else.
     *
     * The second half of the condition is DEV-9's, and it is the one thing
     * this change could have broken. lumilang_load() refuses a document that
     * does not fit the pool (@req CAP-1) and leaves the screen that was up
     * still up - which at this point in a boot is nothing at all. Comparing
     * the active screen is how that is noticed here without keeping a second
     * copy of the rule: a render that succeeded loaded a new screen, a render
     * that was refused did not. So a picker that could not be drawn hands the
     * glass to the set rather than leaving somebody looking at a lit blank. */
    if (provisioned || lv_screen_active() == before) {
        boot_open();
    }

    /* And the last resort, which the bench above has had all along and this
     * path never did. Nothing so far is guaranteed to have drawn: a panel
     * screen that did not fit the pool, a set with no app for plug_home() to
     * enter, an app whose own view was refused - each of those ends here with
     * the glass exactly as panel_display_start() left it, which is LVGL's
     * unthemed default screen with the backlight now on. DEV-9 does not allow
     * that, and the view that says so is already written. It is not a
     * guarantee, only the last thing worth trying: this view is two nodes and
     * a pool with room for fewer refuses it too, and then all a board can do
     * is say so in the log, which lumilang.c does. */
    if (nothing_drawn_yet(before)) {
        render(NULL, NULL);
    }

    panel_gesture_enable(true);
#endif

    /* What has to be true before an image is kept.
     *
     * "The panel drew something" was the old answer and it is the wrong one,
     * because it is not the property whose loss cannot be undone. The
     * bootloader's rollback catches an image that crashes. It does not catch
     * an image that boots, draws a screen, marks itself valid and cannot
     * reach the network - and that image is the real brick: it works, it is
     * permanent, and no future update can ever reach it to replace it. A
     * device is recoverable exactly as long as it can still be updated, so
     * that is the thing probation has to test.
     *
     * The exception is a board with no credentials at all. It has nothing to
     * connect to, so demanding a connection would refuse every image on a
     * fresh board - and rolling back would only reach an equally unprovisioned
     * one. A panel in that state is reachable by the person standing at it,
     * which is the recoverable case, so it confirms.
     *
     * An image that meets neither is simply never confirmed. It keeps running
     * - it may be perfectly usable - and the next reboot returns to the last
     * image that could reach the network. Nothing here forces that reboot:
     * the conservative action is to do nothing and let the fault be undone by
     * the first thing that restarts the board. @req OTA-4 */
    panel_wdog_start();   /* @req DEV-27 */
    bool confirmed = false;
    int ticks = 0;
    for (;;) {
        panel_wdog_tick();
        uint32_t wait = lv_timer_handler();
        /* The active plugin's chance to notice work that finished on another
         * task. On the UI thread by construction, which is the whole point. */
        plug_tick();
        /* Gestures are recognised inside lv_timer_handler(), on the pointer's
         * read callback; this is where what they decided is drawn and acted
         * on. Acting from the callback would mean loading a screen part-way
         * through LVGL's own input processing, which deletes widgets the call
         * stack above is still holding. @req UI-3 */
        panel_gesture_service();
        /* Unconditional. The deferred half of the channel - TREE, SCROLLTO,
         * NEXTAPP - and net_console_service(), which used to be reached only
         * from here under PANEL_SIM and so never advanced the NET-3 console
         * strip on a board. @req LAB-13 */
        ctrl_service();
        panel_globals_service();
        ota_screen_service();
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
        if (confirmed || ++ticks <= 600) {
            continue;
        }
#if PANEL_SIM
        panel_ota_confirm();   /* no Wi-Fi to wait for; a chain-load table's image is on probation. @req OTA-11 */
        confirmed = true;
#else
        if (s_net_up || !panel_wifi_have_creds()) {
            panel_ota_confirm();
            confirmed = true;
        } else if (ticks == 601 || ticks % 3000 == 0) {
            ESP_LOGW(TAG, "this image has not reached the network, so it is "
                          "unconfirmed: a reboot returns to the previous image");
        }
#endif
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
                     panel_darkens(c));
}

/* @req HW-95. LumiLang's densities: panel_dpi(), then both axes where the board states a pixel aspect, swapped while the
 * glass is turned a quarter. */
static void density_apply(const panel_config_t *config)
{
    LUMILANG_SCREEN_SET(dpi, panel_dpi(config));
    double dpi_x, dpi_y;
    board_io_orientation_t turned;
    if (panel_dpi_axes(config, &dpi_x, &dpi_y)) {
        bool quarter = panel_orient_state(&turned) && turned.degrees % 180;
        lumilang_set_dpi_axes(quarter ? dpi_y : dpi_x, quarter ? dpi_x : dpi_y);
    }
}

#if PANEL_SIM
/* The bench's density, shape and idle timer: board.h's geometry, or a board target's (HW-32), or the physics a stored
 * setup line states for these pixels (HW-95). */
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
    panel_config_t stored;
    bool sized = panel_config_load(&stored) == ESP_OK && stored.width == bench.width && stored.height == bench.height &&
                 (stored.diagonal_mm > 0 || (stored.width_mm > 0 && stored.height_mm > 0));
    if (sized) {
        bench.width_mm = stored.width_mm;
        bench.height_mm = stored.height_mm;
        bench.diagonal_mm = stored.diagonal_mm;
        bench.pixel_aspect = stored.pixel_aspect;
    }
    density_apply(&bench);
    panel_idle_begin(&bench);
}
#endif

#if PANEL_SIM
static void bench_nvs_up(void)
{
    esp_err_t nv = nvs_flash_init();
    if (nv == ESP_ERR_NVS_NO_FREE_PAGES || nv == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nv = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nv);
}
#endif

#if !PANEL_SIM
/* @req HW-1. Nothing stored: wait for a setup line - for ever, driving
 * nothing, with no board compiled in; 30 s before the P4's one board starts,
 * for a panel on a wall whose store was erased. False when not set up. */
static bool wait_for_setup(panel_config_t *cfg)
{
    if (panel_setup_wait(cfg->id[0] ? 30 : 0)) {
        /* A stored configuration restarts the board; this is academic. */
        panel_config_load(cfg);
        panel_config_report(cfg);
    }
    if (!cfg->id[0]) {
        ESP_LOGW(TAG, "not set up - no panel is driven; the console still "
                      "takes a setup line");
        return false;
    }
    return true;
}
#endif

void app_main(void)
{
    /* Before anything else allocates, in a build that asked for it. Compiles
     * to nothing in every other build - ctrl_channel.h says why the position
     * matters and what is still outside the window. @req MEA-2 */
    ctrl_heaptrace_boot();
    crash_report_init(), doc_guard_boot();   /* @req DEV-21 @req SEC-22 */

#if PANEL_SIM
    /* The bench target. There is no probe, no pin map and nobody at a console
     * holding one: the machine's panel is a fixed virtual framebuffer, so the
     * whole configuration handshake below is not merely skipped but absent -
     * there is no hardware here it could be describing. */
    /* NVS, which on hardware is brought up as a side effect of reading the
     * board configuration - a path the bench does not take, because there is
     * no probe and nothing to read. The store writes the channel it follows
     * into NVS, so without this the first tap on a set is refused with
     * ESP_ERR_NVS_NOT_INITIALIZED and the loop stops one step from the end. */
    bench_nvs_up();
    screen_confirm_boot();   /* @req HW-73: a configuration on trial counts this boot, or is reverted */

    lv_init();
    lv_tick_set_cb(lvgl_tick_cb);

    lv_display_t *disp = NULL;
    lv_indev_t *indev = NULL;
    ESP_ERROR_CHECK(board_display_init(&disp));
    ESP_ERROR_CHECK(board_touch_init(&indev));
#else
    panel_config_t cfg;
    esp_err_t got = panel_config_load(&cfg);
    screen_confirm_boot();   /* @req HW-73: a configuration on trial counts this boot, or is reverted */
    panel_config_report(&cfg);

    /* The console comes up before the panel does, and says who this board is
     * before anything is driven: a page holding a configuration has to know
     * which board answered before it sends a pin map to it. @req WEB-3 */
    panel_setup_start(got == ESP_OK);
    panel_setup_announce(&cfg);

    if (got != ESP_OK && !wait_for_setup(&cfg)) {
        return;
    }

    if (panel_display_start(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "the panel did not come up - nothing else here is "
                      "useful without it");
        return;
    }
    panel_wifi_coprocessor(&cfg);   /* @req HW-88: before any plugin reaches for the network */
#endif

    /* A no-op call in every build but one - see pluginfs_esp_selftest.h.
     * @req PLG-44 */
    pluginfs_esp_selftest_run();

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
    density_apply(&cfg);
    panel_idle_begin(&cfg);
    panel_keys_start(&cfg);   /* @req HW-33 */
#endif

    lumilang_hooks();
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
     * non-Wi-Fi board without it. `ui_ota_progress` is what an MQTT trigger drives on screen. */
    panel_mqtt_log_start(NULL, ui_ota_progress);
    panel_chain_boot();   /* after the log sink, so the loader's outcome reaches up/log. @req OTA-11 */

    panel_plug_req_publish();   /* and this board's plugin storage: @req PLG-77 */
    plug_start_all();
    panel_lumip_start();   /* @req HW-37 @req HW-39 */
    panel_confirm_start();   /* @req HW-73: the board-settings test, on this task's timers */

    /* 8192 -> 12288 (@req UI-15): a virtualised `each` container rebuilds
     * its realised window from inside LVGL's own scroll-event dispatch - a
     * live drag, not just the deterministic render --scroll path - which is
     * deeper on this task's stack than a render ever was. Measured on the
     * QEMU C3 target: 8192 overflowed within the first live scroll of a
     * document with one virtualised list, taking the panel down in a reboot
     * loop; 12288 held through repeated drags to both ends of the same
     * list. */
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12288, NULL, 5, NULL, 0);

#if !PANEL_SIM
    /* After the UI, so the first connection callback has something to draw on. Absent on the bench: the QEMU
     * fork has no Wi-Fi, and esp_wifi_init() aborts there rather than failing; cap_tcp reaches its OpenCores MAC. */
    panel_wifi_start(on_wifi);
#endif
}
