/* @req WEB-111
 * The panel's own check on the glass (panel/main/panel_confirm.c, unchanged) over a glass with no picture: the timer, the finger
 * and the settings are real, what is drawn is not. The person taps where the check asks; the point the panel reads is the one this
 * board's touch wiring gives under the stored settings, so a setting that is wrong misses here as it does on a board. */
#include "../../panel/main/panel_confirm.c"

#include "panel_glass.h"

static void (*s_timer)(lv_timer_t *timer);
static lumilang_input_filter_t s_finger;
static glass_person_t s_person;
static int64_t s_next_touch_ms;
static bool s_told;

lv_timer_t *lv_timer_create(void (*run)(lv_timer_t *timer), uint32_t period_ms, void *data)
{
    (void) period_ms; (void) data;
    s_timer = run;
    return NULL;
}

/* ---- what the check asks of the screen: nothing is drawn, everything succeeds ---- */
lumilang_err_t lumilang_overlay_load(const char *name, const char *document, const char *state, lumilang_report_t *report)
{
    (void) name; (void) document; (void) state; (void) report;
    return LUMILANG_OK;
}
lumilang_err_t lumilang_overlay_patch(const char *patch) { (void) patch; return LUMILANG_OK; }
void lumilang_overlay_close(void) {}
bool lumilang_input_filter(lumilang_input_filter_t filter) { s_finger = filter; return true; }
void lumilang_refresh_now(void) {}
const char *lumilang_err_name(lumilang_err_t error) { (void) error; return "host"; }
char *builtin_doc(const char *name) { (void) name; return strdup("{}"); }
void confirm_pattern_state(document_text_t *out, const confirm_geometry_t *geometry, const confirm_ask_t *ask, const confirm_view_t *view, bool paper)
{
    (void) geometry; (void) ask; (void) view; (void) paper;
    out->used = 1;
}
bool lumilang_display_size(int *width, int *height)
{
    panel_config_t config;
    bool stored = panel_config_load(&config) == ESP_OK;
    *width = stored ? config.width : 0;
    *height = stored ? config.height : 0;
    return stored;
}
lumilang_screen_t lumilang_screen(void) { return (lumilang_screen_t) {.dpi = 160, .shape = "rect"}; }

/* ---- what it asks of the panel ---- */
void panel_perf_read(panel_perf_t *out) { memset(out, 0, sizeof *out); }
void panel_input_devices(bool *pointer, int *keypads)
{
    panel_config_t config;
    *pointer = panel_config_load(&config) == ESP_OK && (config.touch_sda >= 0 || config.touch_cs >= 0);
    *keypads = 0;
}
bool panel_touch_raw(int *x, int *y, int *strength) { *x = *y = *strength = -1; return false; }
bool panel_display_is_epd(void) { return false; }
void panel_display_full_next(void) {}
void panel_gesture_enable(bool on) { (void) on; }
bool panel_orient_state(board_io_orientation_t *out) { (void) out; return false; }
esp_err_t panel_orient_commit(void) { return ESP_OK; }
esp_err_t panel_orient_apply(int degrees, const char *path) { (void) degrees; (void) path; return ESP_OK; }
void ui_settings_turned(void) {}
void panel_touch_counts(uint32_t *samples, uint32_t *errors) { *samples = *errors = 0; }
void display_test_stop(void) {}
void display_options_close(void) {}
bool panel_touch_calibrate(const int *x, const int *y, const int *raw_x, const int *raw_y, int fit[5]) { return !x && !y && !raw_x && !raw_y && !fit; }
const char *ctrl_fingerprint(void) { return NULL; }

/* ---- the person ---- */
void glass_start(glass_person_t person)
{
    s_person = person;
    panel_confirm_start();
}

void glass_restart(void)
{
    s_asking = s_told = false;
    s_typed[0] = '\0';
    s_to_digits = s_skip = false;
    s_started_ms = now_ms();
}

static void tap_the_corner_shown(void)
{
    panel_config_t config;
    int x, y;
    if (panel_config_load(&config) != ESP_OK) {
        return;
    }
    confirm_corner_box(&s_geometry, confirm_ask_target(s_ask), &x, &y);
    x += s_geometry.target / 2;
    y += s_geometry.target / 2;
    if (s_person.misses > 0) {   /* the middle, where no corner is */
        s_person.misses--;
        x = s_geometry.width / 2;
        y = s_geometry.height / 2;
    }
    lumilang_sample_t sample = {.x = config.touch_mirror_x == s_person.wired_mirror_x ? x : s_geometry.width - 1 - x,
                                .y = config.touch_mirror_y == s_person.wired_mirror_y ? y : s_geometry.height - 1 - y, .down = true};
    s_finger(&sample);
    sample.down = false;
    s_finger(&sample);
}

void glass_tick(void)
{
    s_timer(NULL);
    if (!s_asking) {
        s_told = false;
        s_next_touch_ms = now_ms() + 1000;
        return;
    }
    if (s_ask->input == CONFIRM_DIGITS && !s_told) {
        s_told = true;
        fprintf(stderr, "@@SEEN digits %s\n", s_ask->digits);   /* the number on the glass, for the person and never the page */
    }
    if (s_ask->input == CONFIRM_TOUCH && s_person.taps && now_ms() >= s_next_touch_ms) {
        s_next_touch_ms = now_ms() + 600;
        tap_the_corner_shown();
    }
}
