/* What an AI agent reaches (ctrl_guest.c) over the engine's real layers: every layer of the panel, one nobody listed, a screen of the panel's own, another app, no agent screen; its strokes; and that what it started ends with it.
 * @req SEC-29 */
#include <stdio.h>
#include <string.h>

enum { GLASS_WIDTH = 480, GLASS_HEIGHT = 320, REFRESH_MS = 33 };

#include "lumilang_records_rig.h"
#include "cap_control.h"
#include "ctrl_guest.h"
#include "ctrl_stroke.h"
#include "esp_log.h"
#include "plug.h"

_Static_assert((int) GUEST_ENDS_INPUT == CAP_CONTROL_GUEST_INPUT && (int) GUEST_ENDS_PLUGINS == CAP_CONTROL_GUEST_PLUGINS &&
               (int) GUEST_ENDS_LOG == CAP_CONTROL_GUEST_LOG, "ctrl_guest.h and cap_control.h name the same bits");

static const char DOCUMENT[] = "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"it\",\"width\":\"fill\",\"height\":\"fill\"}}";

/* --- the panel around it */

const plug_entry_t g_plug_set[] = {{.id = "mqtt-link"}, {.id = "mcp-app"}, {.id = "clock"}, {.id = "timer"}};
const size_t g_plug_count = sizeof g_plug_set / sizeof g_plug_set[0];
const char g_plug_own[] = "mqtt-link mcp-app launcher";
static const plug_entry_t *s_active = &g_plug_set[1];
static bool s_app_drawn = true, s_handed_off;
static char s_stopped[64];
static int s_level = ESP_LOG_INFO;

const plug_entry_t *plug_active(void) { return s_active; }
bool plug_view_on_glass(void) { return s_app_drawn; }
bool ui_settings_handed_off(void) { return s_handed_off; }
void stroke_lock(void) {}
void stroke_unlock(void) {}

esp_err_t plug_stop(const plug_entry_t *plugin)
{
    snprintf(s_stopped + strlen(s_stopped), sizeof s_stopped - strlen(s_stopped), "%s ", plugin->id);
    return ESP_OK;
}

esp_log_level_t esp_log_get_default_level(void) { return s_level; }
void __wrap_esp_log_level_set(const char *tag, esp_log_level_t level) { if (!strcmp(tag, "*")) s_level = level; }

/* --- */

static void rule(const char *what, bool holds)
{
    start(what);
    if (!holds) broke("%s", "it does not.");
    else passed();
}

static bool shows_only(const char *name)
{
    return !strcmp(name, "sys_nav") || !strcmp(name, "sys_gesture") || !strcmp(name, "sys_console") || !strcmp(name, "sys_fps");
}

static lumilang_err_t layer_open(const char *name)
{
    lumilang_report_t report;
    return !strcmp(name, "sys_overlay") ? lumilang_overlay_load("prompt", DOCUMENT, NULL, &report) : lumilang_layer_load(name, DOCUMENT, NULL, &report);
}

static void layer_shut(const char *name)
{
    if (!strcmp(name, "sys_overlay")) lumilang_overlay_close();
    else lumilang_layer_close(name);
}

static void a_layer_of_the_panel_keeps_it_out(int count, const char **names)
{
    char what[120];
    for (int index = 0; index < count; index++) {
        snprintf(what, sizeof what, "%s: %s", names[index], shows_only(names[index]) ? "shows and asks nothing, the agent goes on" : "the agent is out while it is up, and back after");
        bool loaded = layer_open(names[index]) == LUMILANG_OK, during = ctrl_guest_may();
        layer_shut(names[index]);
        rule(what, loaded && during == shows_only(names[index]) && ctrl_guest_may());
    }
}

static void more_than_one(void)
{
    rule("two sheets, one closed: the other still keeps it out", (layer_open("sys_settings"), layer_open("sys_overlay"), layer_shut("sys_settings"), !ctrl_guest_may()));
    layer_shut("sys_overlay");
    lumilang_report_t report;
    layer_open("sys_overlay");
    lumilang_layer_load("sys_overlay", "{", NULL, &report);
    layer_shut("sys_overlay");
    rule("a sheet reloaded with a broken document, then closed: the agent is back", ctrl_guest_may());
}

static void only_its_own_screen_in_front(void)
{
    ctrl_guest_service();
    rule("its screen in front: open", ctrl_guest_may() && ctrl_guest_open());
    s_active = &g_plug_set[2];
    rule("another app in front", !ctrl_guest_may());
    s_active = NULL;
    rule("no app in front", !ctrl_guest_may());
    s_active = &g_plug_set[1];
    s_app_drawn = false;
    rule("the app's view is not what the glass shows", !ctrl_guest_may());
    s_app_drawn = true;
    s_handed_off = true;
    rule("the settings handed over to an app", !ctrl_guest_may());
    s_handed_off = false;
    ctrl_guest_service();
    ctrl_guest_screen(false);
    rule("the app shows its own page: shut at once, before the UI task's next pass", !ctrl_guest_may() && !ctrl_guest_open());
    ctrl_guest_screen(true);
    rule("the agent's screen again", ctrl_guest_may());
}

static void words(void)
{
    static const char *const NONE[] = {"KEY BACK", "LOCALE de", "ROTATE 90", "FOLLOW HOLD", "NEXT", "TREEX", "tree", "", " TREE", "NVS x", "SHOT", "INFORMATION"};
    static const char *const SCREEN[] = {"TREE", "TAP 1 2", "DOWN 1 2", "MOVE 1 2", "UP", "SWIPE 1 2 3 4", "SCROLL a 1", "SCROLLTO a", "INFO", "HEALTH", "MEM", "WAKE"};
    bool holds = ctrl_guest_word("PLUGSTART clock") == CTRL_GUEST_FREE && ctrl_guest_word("DEBUG 4") == CTRL_GUEST_FREE;
    for (size_t index = 0; index < sizeof NONE / sizeof NONE[0]; index++) holds &= ctrl_guest_word(NONE[index]) == CTRL_GUEST_UNKNOWN;
    for (size_t index = 0; index < sizeof SCREEN / sizeof SCREEN[0]; index++) holds &= ctrl_guest_word(SCREEN[index]) == CTRL_GUEST_SCREEN;
    rule("a verb is one of the few listed, whole; every other is unknown", holds);
}

static void strokes(void)
{
    stroke_pt_t none = {0}, out;
    stroke_reset();
    stroke_push_guest(STROKE_DOWN, 5, 5, 0, 0, 0, 0);
    stroke_read(100, none, &out);
    rule("an agent's press is told as one", stroke_guest_waits() && stroke_guest_read() && out.pressed);
    stroke_push_guest(STROKE_TAP, 5, 5, 0, 0, 0, 0);
    stroke_push(STROKE_TAP, 7, 7, 0, 0, 0, 0, false);
    rule("dropped, it was held down", stroke_drop_guest());
    for (int at = 120; at < 1000 && !(out.pressed && out.x == 7); at += 20) stroke_read(at, none, &out);
    rule("and the next one's own tap is played, not the agent's", out.pressed && out.x == 7 && !stroke_guest_read() && !stroke_guest_waits());
    stroke_reset();
    stroke_push(STROKE_DOWN, 5, 5, 0, 0, 0, 0, false);
    stroke_read(200, none, &out);
    stroke_push_guest(STROKE_MOVE, 50, 50, 0, 0, 0, 0);
    stroke_push(STROKE_MOVE, 60, 60, 0, 0, 0, 0, false);
    stroke_read(220, none, &out);
    rule("a stroke an agent's move steered is an agent's, a later move or not", stroke_guest_read());
    stroke_reset();
    stroke_read(300, none, &out);
}

static void what_it_started_ends(void)
{
    rule("no library, home screen or system app is its to start", !ctrl_guest_plugin(&g_plug_set[0], true) && !ctrl_guest_plugin(&g_plug_set[1], true) && ctrl_guest_plugin(&g_plug_set[2], true));
    rule("it stops only what it started", !ctrl_guest_plugin(&g_plug_set[2], false) && !ctrl_guest_plugin(&g_plug_set[0], false));
    ctrl_guest_ran(&g_plug_set[2], true);
    ctrl_guest_ran(&g_plug_set[3], true);
    rule("which it may", ctrl_guest_plugin(&g_plug_set[3], false));
    ctrl_guest_ran(&g_plug_set[3], false);
    ctrl_guest_log(true);
    s_level = ESP_LOG_DEBUG;
    ctrl_guest_log(true);
    s_level = ESP_LOG_VERBOSE;
    ctrl_guest_end(CAP_CONTROL_GUEST_LOG);
    ctrl_guest_service();
    rule("its log level goes back at once, the plugin it runs stays", s_level == ESP_LOG_INFO && !s_stopped[0]);
    ctrl_guest_end(CAP_CONTROL_GUEST_PLUGINS);
    ctrl_guest_service();
    rule("with the permission its plugin stops, once", !strcmp(s_stopped, "clock "));
    ctrl_guest_end(CAP_CONTROL_GUEST_PLUGINS | CAP_CONTROL_GUEST_LOG);
    ctrl_guest_service();
    rule("and nothing else does later", !strcmp(s_stopped, "clock ") && s_level == ESP_LOG_INFO);
    ctrl_guest_log(true);
    s_level = ESP_LOG_DEBUG;
    ctrl_guest_log(false);
    s_level = ESP_LOG_WARN;
    ctrl_guest_end(CAP_CONTROL_GUEST_LOG);
    rule("a level somebody else set after it stays", s_level == ESP_LOG_WARN);
}

int main(int argc, char **argv)
{
    static const char *table[6];   /* the engine names its layers once and keeps the table */
    const char *news[] = {"sys_news"};   /* one no image has yet: a new layer is a sheet until it is listed */
    table[0] = news[0];
    for (int index = 1; index < 6 && index + 1 < argc; index++) table[index] = argv[index + 1];
    world();
    lumilang_layers_name(table, argc - 1);
    lumilang_report_t report;
    rig_load(DOCUMENT, NULL, &report);
    rule("no agent screen yet: nothing is reached", !ctrl_guest_may());
    ctrl_guest_screen(true);
    rule("main.c lists as many layers as the engine holds", argc == 7);
    a_layer_of_the_panel_keeps_it_out(1, news);
    table[0] = argv[1];
    a_layer_of_the_panel_keeps_it_out(argc - 1, (const char **) argv + 1);
    more_than_one();
    only_its_own_screen_in_front();
    words();
    strokes();
    what_it_started_ends();
    printf("\nSEC-29: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
