/* An app left gives its screen back before the next app's view is asked for, on the records build, with words on the glass
 * where that view is refused. main.c's render() (main_glass.inc, cut out by test_screens_free_first.py) over the real
 * panel_gesture.c, whose "no room" notice a refusal for memory gets.
 * @req DEV-72 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lumilang_records_rig.h"
#include "lumilang_input.h"

#define TAG builtin_doc_tag   /* each panel file names its own TAG */
#include "../main/builtin_doc.c"
#undef TAG
#define TAG gesture_tag
#include "../main/panel_gesture.c"
#undef TAG
#include "doc_guard.h"
#include "esp_err.h"
#include "lumilang_imath.h"
#include "ota_screen.h"
#include "plug_doc.h"
#include "plug_view.h"

/* ------------------------------------------------ the panel around the two files */

int64_t esp_timer_get_time(void) { return (int64_t) rig_now() * 1000; }
bool display_test_active(void) { return false; }
void display_test_stop(void) {}
void display_test_service(wake_t *wake, uint32_t now) { (void) wake; (void) now; }
bool display_options_active(void) { return false; }
void display_options_close(void) {}
void display_options_service(void) {}
bool ui_settings_visible(void) { return false; }
bool ui_settings_handed_off(void) { return false; }
void ui_settings_hide(void) {}
void ui_settings_took_back(void) {}
void ui_settings_show(void) {}
void ui_settings_service(void) {}
void panel_theme_service(void) {}
void panel_backlight_service(void) {}
void panel_backlight_dim(bool dim) { (void) dim; }
bool panel_display_is_epd(void) { return false; }
esp_err_t panel_pref_timeout_store(int dim_s, int off_s) { (void) dim_s; (void) off_s; return ESP_OK; }
plug_back_t plug_back(bool force) { (void) force; return PLUG_BACK_NOWHERE; }
bool plug_at_home(void) { return true; }
static int s_homes;
const plug_entry_t *plug_home(void) { s_homes++; return NULL; }
void panel_home(void) { s_homes++; }

const char plug_view_keep[] = "";
const char plug_view_doc[] = "";
const char plug_view_boot[] = "";
esp_err_t ui_boot_show(void) { return ESP_OK; }
bool ui_boot_up(void) { return false; }
bool plug_boot_ended(void) { return true; }
bool doc_guard_admit(uint64_t id) { (void) id; return true; }
void doc_guard_rendered(void) {}
const plug_doc_t *plug_view_waiting(void) { return NULL; }
plug_doc_t *plug_view_take(void) { return NULL; }
bool ota_screen_up(void) { return false; }
bool panel_confirm_showing(void) { return false; }
static esp_err_t s_render_said;
void plug_set_render_result(esp_err_t err, const char *report) { (void) report; s_render_said = err; }
static bool s_no_memory;   /* the next view is refused for memory */
esp_err_t lumilang_render_view(const char *doc, const char *state_json, lumilang_report_t *report)
{
    return s_no_memory ? ESP_ERR_NO_MEM : lumilang_load(doc, state_json, report);
}
esp_err_t lumilang_patch_view(const char *state_json, lumilang_report_t *report) { return lumilang_patch(state_json, report); }

static const char *const TAG = "main";
#include "main_glass.inc"

/* ------------------------------------------------------------------- the apps */

#define LABELS "{\"type\":\"label\",\"text\":\"a row\"},{\"type\":\"label\",\"text\":\"a row\"},{\"type\":\"label\",\"text\":\"a row\"},"
static const char *FULL = "{\"lumilang\":1,\"id\":\"full\",\"root\":{\"type\":\"col\",\"children\":[" LABELS LABELS LABELS LABELS LABELS
                          "{\"type\":\"label\",\"id\":\"it\",\"text\":\"full\"}]}}";
static const char *SMALL = "{\"lumilang\":1,\"id\":\"small\",\"root\":{\"type\":\"label\",\"id\":\"it\",\"text\":\"small\"}}";
static const char *BROKEN = "{\"lumilang\":1,\"root\":";

static const char *s_view;
static uint32_t s_used_when_asked;
static const char *asked_view(void)
{
    s_used_when_asked = rig_memory_used();
    return s_view;
}
static const plug_api_t s_api = { .view = asked_view };
static const plug_entry_t s_first = { .id = "first", .api = &s_api }, s_second = { .id = "second", .api = &s_api };

static void show(const plug_entry_t *app, const char *view)
{
    s_view = view;
    render(app, NULL);
    rig_run(rig_now() + 40);
}

static void the_screen_left_goes_before_the_next_is_asked_for(void)
{
    show(&s_first, SMALL);
    show(&s_first, FULL);
    uint32_t full = rig_memory_used();
    show(&s_second, SMALL);
    start("the app left has given its screen back when the next one's view is asked for");
    if (s_used_when_asked + 1000 > full) broke("%u B held with the first app up, %u B when asked.", (unsigned) full, (unsigned) s_used_when_asked);
    else passed();
    start("and the next one is up");
    if (strcmp(rig_text("it"), "small") || !on_glass(&s_second)) broke("the glass shows \"%s\".", rig_all_text());
    else passed();
}

static void a_refused_view_leaves_words(void)
{
    show(&s_first, SMALL);
    show(&s_first, BROKEN);
    start("a view the app on the glass could not take keeps its screen");
    if (strcmp(rig_text("it"), "small")) broke("the glass shows \"%s\".", rig_all_text());
    else passed();

    show(&s_second, BROKEN);
    start("an app opened whose view is refused leaves words, not a black glass");
    if (!strstr(rig_all_text(), "could not be shown") || s_render_said == ESP_OK) broke("the glass shows \"%s\".", rig_all_text());
    else passed();
    show(&s_first, SMALL);
    start("and the way home still draws");
    if (strcmp(rig_text("it"), "small")) broke("the glass shows \"%s\".", rig_all_text());
    else passed();

    s_homes = 0;
    s_no_memory = true;
    show(&s_second, SMALL);
    s_no_memory = false;
    start("one refused for memory says so");
    if (strcmp(rig_shown(), "Not enough memory to show this")) broke("the glass says \"%s\".", rig_shown());
    else passed();
    rig_run(rig_now() + NO_ROOM_MS + 100);
    start("and then goes home");
    if (s_homes != 1 || lumilang_unloaded()) broke("%d homes, unloaded %d.", s_homes, lumilang_unloaded());
    else passed();
}

/* The pill's words as drawn over the glass; "" while it is hidden. */
static const char *pill(void)
{
    static char words[64];
    lumilang_dump_record_t row;
    rig_run(rig_now() + 40);
    snprintf(words, sizeof words, "%s", rig_record_in(rig_overlay(), "sys_said", &row) && row.text ? row.text : "");
    return words;
}

static void the_pill_waits_for_settings(void)
{
    panel_gesture_enable(true);
    panel_gesture_say(PANEL_SAY_OPENING, 10000);
    start("Settings waiting for memory says it is opening");
    if (strcmp(pill(), "opening Settings")) broke("the pill says \"%s\".", pill());
    else passed();
    lumilang_sample_t touch = {.x = 240, .y = 160, .down = true};
    read_cb(&touch);
    panel_gesture_service();
    start("a press takes that back");
    if (panel_gesture_saying() != PANEL_SAY_NOTHING || pill()[0]) broke("the pill says \"%s\".", pill());
    else passed();
    touch.down = false;
    read_cb(&touch);

    panel_gesture_say(PANEL_SAY_OPENING, 10000);
    panel_gesture_enable(false);   /* what a trial of board settings does as it begins to ask */
    panel_gesture_say(PANEL_SAY_NO_ROOM, 4000);
    start("a trial that asks the glass ends the wait, and nothing is said over it");
    if (panel_gesture_saying() != PANEL_SAY_NOTHING || pill()[0]) broke("the pill says \"%s\".", pill());
    else passed();
    panel_gesture_enable(true);
}

int main(void)
{
    (void) nothing_drawn_yet;   /* lvgl_task()'s, not asked here */
    static const char *const names[] = {"sys_settings", "sys_nav", "sys_overlay", "sys_gesture", "sys_console", "sys_fps"};
    world();
    lumilang_layers_name(names, sizeof names / sizeof names[0]);
    show(&s_first, SMALL);
    panel_gesture_start(480, 320, 150, false);
    panel_idle_start(0, 0, false);
    the_screen_left_goes_before_the_next_is_asked_for();
    a_refused_view_leaves_words();
    the_pill_waits_for_settings();
    printf("screens free first: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
