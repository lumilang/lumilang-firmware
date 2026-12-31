/* What is not on the glass holds no memory, on the records build: the edge swipe's handle and the "already home" pill let
 * go of their document once both are gone, and an app left gives its screen back before the next app's view is asked for,
 * with words on the glass where that view is refused. The real panel_gesture.c, and main.c's render() (main_glass.inc,
 * cut out by test_screens_free_first.py).
 * @req DEV-72 @req UI-3 */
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

/* ------------------------------------------------------------------ the handle */

static void pass_ms(uint32_t ms)
{
    for (uint32_t until = rig_now() + ms; rig_now() < until;) {
        rig_run(rig_now() + 20);
        panel_gesture_service();
    }
}

static bool shown_in_layer(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record_in(rig_overlay(), id, &row);
}

static bool handle_held(void) { return lumilang_layer_patch("sys_gesture", "{\"go\":0}") == LUMILANG_OK; }

static void finger(int32_t y, bool down)
{
    rig_run(rig_now() + 20);
    lumilang_sample_t sample = { 240, y, rig_now(), down };
    read_cb(&sample);
    panel_gesture_service();
}

/* A stroke down from the top edge, let go short of its commit; whether its handle showed. */
static bool short_stroke(void)
{
    for (int32_t y = 1; y <= 31; y += 10) finger(y, true);
    rig_run(rig_now() + 20);
    bool shown = shown_in_layer("sys_gesture_handle");
    finger(31, false);
    return shown;
}

static void the_handle_goes_with_its_document(void)
{
    start("no document is held before the first stroke");
    if (handle_held()) broke("the handle's document is loaded.");
    else passed();
    for (int round = 1; round <= 2; round++) {
        bool shown = short_stroke(), during = handle_held();
        pass_ms(GONE_MS / 2);
        bool fading = handle_held();
        pass_ms(GONE_MS);
        start(round == 1 ? "a stroke shows the handle, and its document goes once it has faded" : "and the next stroke does the same");
        if (!shown || !during || !fading || handle_held())
            broke("shown %d, held in the stroke %d, in the fade %d, after it %d.", shown, during, fading, handle_held());
        else passed();
    }
}

static void the_pill_stays_its_time(void)
{
    short_stroke();
    say_home();   /* the pill comes up while the handle fades, as after a home swipe at home */
    pass_ms(SAID_MS - 200);
    start("\"already home\" outlasts the handle's fade");
    if (!shown_in_layer("sys_said") || shown_in_layer("sys_gesture_handle"))
        broke("pill %d, handle %d.", shown_in_layer("sys_said"), shown_in_layer("sys_gesture_handle"));
    else passed();
    pass_ms(400);
    start("and takes the document with it");
    if (handle_held()) broke("the document is still loaded.");
    else passed();
}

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

int main(void)
{
    (void) nothing_drawn_yet;   /* lvgl_task()'s, not asked here */
    static const char *const names[] = {"sys_settings", "sys_nav", "sys_overlay", "sys_gesture", "sys_console", "sys_fps"};
    world();
    lumilang_layers_name(names, sizeof names / sizeof names[0]);
    show(&s_first, SMALL);
    panel_gesture_start(480, 320, 150, false);
    panel_idle_start(0, 0, false);
    the_handle_goes_with_its_document();
    the_pill_stays_its_time();
    the_screen_left_goes_before_the_next_is_asked_for();
    a_refused_view_leaves_words();
    printf("screens free first: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
