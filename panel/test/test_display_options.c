/* The Display screen (display_options.c) against screen_confirm.c and a fake store: which controls each bus shows, that a
 * change reaches storage only through panel_settings_propose() and goes on trial exactly when the generated FIELDS table
 * classes its field CONFIRM, the restart, kept, reverted and FREE-only paths of dtest/resume, the pixel clock's picks, and
 * the hand-over between the test and this screen. A line "FAIL" and exit 1 on any miss. `--document BUS` prints the
 * document of a board on that bus for the renderer. Built by test_display_options.py.
 * @req UI-119 @req HW-197 */
#define panel_settings_propose settings_propose_unwatched
#include "../main/screen_confirm.c"
#undef panel_settings_propose

#include "board_io.h"
#include "board_io_orient.h"
#include "display_options.h"
#include "display_test.h"
#include "esp_log.h"
#include "lumilang.h"
#define panel_nvs_text_set nvs_text_set_unwatched
#define panel_nvs_byte_set nvs_byte_set_unwatched
#define panel_nvs_count_set nvs_count_set_unwatched
#define panel_nvs_erase nvs_erase_unwatched
#include "fake_panel_nvs.h"
#undef panel_nvs_text_set
#undef panel_nvs_byte_set
#undef panel_nvs_count_set
#undef panel_nvs_erase

esp_log_level_t host_log_level = ESP_LOG_ERROR;   /* the shim's logger reads it; host_shim.c is not linked */

/* ---- the generated FIELDS table, its classes only ------------------------------------------------------------- */

typedef enum { SETUP_FREE, SETUP_CONFIRM } field_class_t;
typedef struct {
    const char *key;
    field_class_t confirm;
} setup_field_t;
typedef struct {
    const char *name;
    unsigned buses;
    const char *keys, *text;
} setup_lack_t;
#define SETUP_FIELD(class, key, kind, member, count) {key, class}
#define SETUP_TEXT(class, key, member) {key, class}
#include "../main/setup_fields.inc"

bool panel_setup_key_confirms(const char *key)
{
    for (size_t index = 0; index < sizeof(FIELDS) / sizeof(FIELDS[0]); index++) {
        if (!strcmp(FIELDS[index].key, key)) {
            return FIELDS[index].confirm == SETUP_CONFIRM;
        }
    }
    return true;
}

int panel_setup_line(const panel_config_t *config, char *out, size_t size)
{
    return snprintf(out, size, "id=%s bus=%d w=%d swap_xy=%d mirror_x=%d mirror_y=%d invert=%d bgr=%d swap_bytes=%d gap=%d,%d bl_low=%d "
                    "rgbrst=%d bb=%d rgb=%d blhz=%d", config->id, (int) config->bus, config->width, config->swap_xy, config->mirror_x,
                    config->mirror_y, config->invert, config->bgr, config->swap_bytes, config->gap_x, config->gap_y,
                    config->backlight_active_low, config->rgb.restart_vsync, config->rgb.bb_lines, config->rgb.pclk_hz, config->backlight_pwm_hz);
}

/* ---- the store, watched: a write from the screen outside panel_settings_propose() is a direct write ------------ */

static panel_config_t s_current, s_previous;
static bool s_have_current, s_have_previous, s_kept_any;
static int s_watching, s_proposing, s_direct_writes, s_proposals, s_restarts;

static void written(const char *space, const char *key)
{
    bool resume = space && !strcmp(space, "dtest") && !strcmp(key, "resume");
    if (s_watching && !s_proposing && !resume) {
        printf("  direct write: %s/%s\n", space ? space : "config", key ? key : "");
        s_direct_writes++;
    }
}

esp_err_t panel_settings_propose(const panel_config_t *config, const char *source, bool live)
{
    s_proposing++;
    s_proposals++;
    esp_err_t outcome = settings_propose_unwatched(config, source, live);
    s_proposing--;
    return outcome;
}

esp_err_t panel_config_keep_previous(void)
{
    written(NULL, "panelprev");
    s_previous = s_current;
    s_have_previous = s_have_current;
    s_kept_any = true;
    return ESP_OK;
}
esp_err_t panel_config_store(const panel_config_t *config)
{
    written(NULL, "panel");
    s_current = *config;
    s_have_current = true;
    return ESP_OK;
}
esp_err_t panel_config_load(panel_config_t *config)
{
    memset(config, 0, sizeof(*config));
    if (s_have_current) {
        *config = s_current;
    }
    return s_have_current ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t panel_config_previous(panel_config_t *config)
{
    *config = s_previous;
    return s_kept_any && s_have_previous ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t panel_config_forget_previous(void)
{
    written(NULL, "panelprev");
    s_have_previous = false;
    return ESP_OK;
}
esp_err_t panel_config_forget(void)
{
    written(NULL, "panel");
    s_have_current = false;
    return ESP_OK;
}
esp_err_t panel_config_restore(char *id, size_t size)
{
    written(NULL, "panel");
    if (!s_kept_any) {
        return ESP_ERR_NOT_FOUND;
    }
    panel_config_t was = s_current;
    s_current = s_previous;
    s_previous = was;
    snprintf(id, size, "%s", s_current.id);
    return ESP_OK;
}

/* fake_panel_nvs.h's setters, seen first by the watcher. */
void panel_nvs_text_set(const char *space, const char *key, const char *value)
{
    written(space, key);
    nvs_text_set_unwatched(space, key, value);
}
void panel_nvs_byte_set(const char *space, const char *key, int value)
{
    written(space, key);
    nvs_byte_set_unwatched(space, key, value);
}
void panel_nvs_count_set(const char *space, const char *key, uint32_t value)
{
    written(space, key);
    nvs_count_set_unwatched(space, key, value);
}
void panel_nvs_erase(const char *space, const char *key)
{
    written(space, key);
    nvs_erase_unwatched(space, key);
}

bool panel_ota_unconfirmed(void) { return false; }
void panel_ota_confirm(void) {}
void panel_trial_guard_start(int seconds) { (void) seconds; }
void panel_trial_guard_stop(void) {}
void panel_confirm_wake(void) {}
static bool s_checking;
bool panel_confirm_showing(void) { return s_checking; }
void panel_confirm_restart(void) { s_restarts++; }
void panel_setup_mqtt_connected(void) {}
const char *panel_confirm_firmware(void) { return "0.9.0+test"; }
void panel_confirm_random(uint8_t *out, size_t size) { memset(out, 7, size); }
void panel_restart_planned(void) { s_restarts++; }
const char *esp_err_to_name(esp_err_t code) { return code == ESP_OK ? "ESP_OK" : "error"; }   // namecheck: ok ESP-IDF's name, faked
int panel_backlight_slot(panel_bus_t bus) { return bus == PANEL_BUS_RGB ? 4 : 6; }

/* ---- the panel and lumilang, faked ------------------------------------------------------------------------------- */

static char s_loaded[16384];
static bool s_overlay_up, s_live_turns = true, s_dims, s_epd, s_test_up;
static int s_closes, s_sheet_hides, s_test_requested = -1, s_test_stops, s_degrees;
static void (*s_settings_hook)(void);

lumilang_err_t lumilang_overlay_load(const char *name, const char *doc_json, const char *state_json, lumilang_report_t *report)
{
    (void) state_json;
    memset(report, 0, sizeof(*report));
    snprintf(s_loaded, sizeof(s_loaded), "%s", doc_json);
    s_overlay_up = !strcmp(name, "display_options");
    return LUMILANG_OK;
}
void lumilang_overlay_close(void) { s_closes++; s_overlay_up = false; }
const char *lumilang_err_name(lumilang_err_t code) { (void) code; return "refused"; }   // namecheck: ok lumilang.h's name, faked
bool panel_orient_live_capable(void) { return s_live_turns; }
bool panel_orient_state(board_io_orientation_t *out)
{
    memset(out, 0, sizeof(*out));
    out->degrees = s_degrees;
    return true;
}
bool panel_backlight_dims(void) { return s_dims; }
int panel_backlight_level(void) { return 42; }
bool panel_display_is_epd(void) { return s_epd; }
bool display_test_available(bool paper) { return !paper; }
void ui_settings_hide(void) { s_sheet_hides++; }
void display_test_request(display_test_mode_t mode) { s_test_requested = (int) mode; }
bool display_test_active(void) { return s_test_up; }
void display_test_stop(void) { s_test_stops++; s_test_up = false; }
void display_test_set_settings_hook(void (*hook)(void)) { s_settings_hook = hook; }

/* ---- the test ------------------------------------------------------------------------------------------------- */

static int failures;

static void expect(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

/* Each control the screen may show, its setup field, and where the field lives: written here, not read from the screen. */
typedef struct {
    const char *name, *field;
    size_t offset, size;
    unsigned buses;   /* bit per panel_bus_t it belongs on */
} expected_t;
#define ON(bus) (1u << (bus))
#define CONTROLLERS (ON(PANEL_BUS_SPI) | ON(PANEL_BUS_I80) | ON(PANEL_BUS_QSPI))
#define EVERY_BUS (CONTROLLERS | ON(PANEL_BUS_RGB) | ON(PANEL_BUS_DSI))
static const expected_t EXPECTED[] = {
    {"swap_xy", "swap_xy", offsetof(panel_config_t, swap_xy), sizeof(bool), EVERY_BUS},
    {"mirror_x", "mirror_x", offsetof(panel_config_t, mirror_x), sizeof(bool), EVERY_BUS},
    {"mirror_y", "mirror_y", offsetof(panel_config_t, mirror_y), sizeof(bool), EVERY_BUS},
    {"invert", "invert", offsetof(panel_config_t, invert), sizeof(bool), CONTROLLERS},
    {"bgr", "bgr", offsetof(panel_config_t, bgr), sizeof(bool), CONTROLLERS | ON(PANEL_BUS_DSI)},
    {"swap_bytes", "swap_bytes", offsetof(panel_config_t, swap_bytes), sizeof(bool), CONTROLLERS},
    {"gap_x", "gap", offsetof(panel_config_t, gap_x), sizeof(int), CONTROLLERS},
    {"gap_y", "gap", offsetof(panel_config_t, gap_y), sizeof(int), CONTROLLERS},
    {"bl_low", "bl_low", offsetof(panel_config_t, backlight_active_low), sizeof(bool), EVERY_BUS},
    {"blhz", "blhz", offsetof(panel_config_t, backlight_pwm_hz), sizeof(int), EVERY_BUS},
    {"rgbrst", "rgbrst", offsetof(panel_config_t, rgb.restart_vsync), sizeof(bool), ON(PANEL_BUS_RGB)},
    {"bb", "bb", offsetof(panel_config_t, rgb.bb_lines), sizeof(int), ON(PANEL_BUS_RGB)},
    {"pclk", "rgb", offsetof(panel_config_t, rgb.pclk_hz), sizeof(int), ON(PANEL_BUS_RGB)},
};
#define EXPECTED_COUNT (sizeof(EXPECTED) / sizeof(EXPECTED[0]))
static const panel_bus_t BUSES[] = {PANEL_BUS_SPI, PANEL_BUS_I80, PANEL_BUS_QSPI, PANEL_BUS_RGB, PANEL_BUS_DSI};

#define BENCH_MIN "bench-min"   /* test_display_options.py's rgb board: 16 MHz, a stated minimum of 12 */

static panel_config_t board(panel_bus_t bus, bool backlight_pin)
{
    panel_config_t config;
    memset(&config, 0, sizeof(config));
    if (bus == PANEL_BUS_RGB) {
        snprintf(config.id, sizeof(config.id), "%s", BENCH_MIN);
    } else {
        snprintf(config.id, sizeof(config.id), "bench-%d", (int) bus);
    }
    config.bus = bus;
    config.width = 480;
    memset(config.sig, -1, sizeof(config.sig));
    config.sig[panel_backlight_slot(bus)] = backlight_pin ? 38 : -1;
    config.rgb.pclk_hz = 16000000;
    return config;
}

/* A board on `bus` stored and kept, nothing on trial, the screen closed. */
static void fresh(panel_config_t config)
{
    s_watching = 0;
    display_options_close();
    fake_nvs_reset();
    s_current = s_previous = config;
    s_have_current = s_have_previous = s_kept_any = true;
    digest_note("kept", &config);
    s_kept_hook = NULL;
    s_direct_writes = s_proposals = s_restarts = s_closes = s_sheet_hides = s_test_stops = 0;
    s_test_requested = -1;
    s_test_up = false;
    s_watching = 1;
}

static void verb(const char *text)
{
    display_options_event(text);
}

static void open_screen(void)
{
    verb(DISPLAY_OPTIONS_VERB);
    display_options_service();
}

static bool shown(const char *name)
{
    char id[48];
    snprintf(id, sizeof(id), "\"id\":\"display_%s\"", name);
    return strstr(s_loaded, id) != NULL;
}

/* One step of the control from what is stored: a flip, one more, or the next pick. */
static void change(const expected_t *control)
{
    char text[64];
    if (control->size == sizeof(bool)) {
        snprintf(text, sizeof(text), DISPLAY_OPTIONS_VERB ".flag.%s", control->name);
        verb(text);
    } else if (!strcmp(control->field, "gap")) {
        snprintf(text, sizeof(text), DISPLAY_OPTIONS_VERB ".more.%s", control->name);
        verb(text);
    } else {
        snprintf(text, sizeof(text), DISPLAY_OPTIONS_VERB ".choice.%s", control->name);
        display_options_text(text, !strcmp(control->name, "bb") ? "4" : !strcmp(control->name, "blhz") ? "5000" : "14000000");
    }
}

/* The next boot as app_main runs it: the trial's step, then the screen's. */
static confirm_boot_t boot(void)
{
    s_watching = 0;
    confirm_boot_t step = screen_confirm_boot();
    s_test_requested = -1;
    display_options_boot(step);
    s_watching = 1;
    return step;
}

static void verdict(confirm_state_t state)
{
    s_watching = 0;
    confirm_ask_t ask = {.input = CONFIRM_BENCH, .state = state};
    screen_confirm_verdict(&ask);
    s_watching = 1;
}

static void check_presence(void)
{
    for (size_t bus = 0; bus < sizeof(BUSES) / sizeof(BUSES[0]); bus++) {
        for (int pin = 0; pin < 2; pin++) {
            fresh(board(BUSES[bus], pin));
            open_screen();
            int wrong = 0;
            for (size_t index = 0; index < EXPECTED_COUNT; index++) {
                bool wanted = (EXPECTED[index].buses & ON(BUSES[bus])) && (pin || (strcmp(EXPECTED[index].name, "bl_low") && strcmp(EXPECTED[index].name, "blhz")));
                if (shown(EXPECTED[index].name) != wanted) {
                    printf("  bus %d pin %d: %s %s\n", (int) BUSES[bus], pin, EXPECTED[index].name, wanted ? "missing" : "shown");
                    wrong++;
                }
            }
            char what[96];
            snprintf(what, sizeof(what), "bus %d, backlight pin %s: exactly the controls its bus supports", (int) BUSES[bus], pin ? "set" : "none");
            expect(wrong == 0, what);
        }
    }
    fresh(board(PANEL_BUS_SPI, true));
    s_live_turns = false;
    open_screen();
    expect(!shown("rot"), "rotation absent where the glass cannot turn live");
    s_live_turns = s_dims = true;
    s_degrees = 90;
    display_options_turned();
    expect(shown("rot") && strstr(s_loaded, "\"value\":\"90\",\"on\":{\"submit\":\"" SETTINGS_VERB_ROTATE "\"") != NULL,
           "rotation is UI-115's field and verb, at the turn the glass is in");
    expect(shown("bright") && strstr(s_loaded, "\"emit\":\"" SETTINGS_VERB_BRIGHTNESS "\"") != NULL,
           "brightness is UI-120's slider verb where the board dims");
    s_dims = false;
    s_degrees = 0;
    s_epd = true;
    expect(!display_options_available(), "e-paper: no Display row");
    s_epd = false;
    expect(display_options_available(), "a stored colour panel: the Display row");
    s_have_current = false;
    expect(!display_options_available(), "nothing stored: no Display row");
}

static size_t differences(const panel_config_t *one, const panel_config_t *other, const expected_t *except)
{
    size_t count = 0;
    for (size_t at = 0; at < sizeof(panel_config_t); at++) {
        bool inside = except && at >= except->offset && at < except->offset + except->size;
        count += !inside && ((const char *) one)[at] != ((const char *) other)[at];
    }
    return count;
}

/* The board a control belongs on: rgb for an rgb-only control, else spi. */
static panel_bus_t home_bus(const expected_t *control)
{
    return control->buses & ON(PANEL_BUS_SPI) ? PANEL_BUS_SPI : PANEL_BUS_RGB;
}

/* `control` changed alone and applied: through propose only, exactly that field moved, on trial as FIELDS says, Apply said so. */
static bool applied_alone(const expected_t *control, const panel_config_t *kept, bool confirms)
{
    open_screen();
    change(control);
    bool says = strstr(s_loaded, confirms ? "Apply, restart and confirm" : "\"text\":\"Apply and restart\"") != NULL;
    verb(DISPLAY_OPTIONS_VERB ".apply");
    bool moved = memcmp((char *) &s_current + control->offset, (const char *) kept + control->offset, control->size) != 0;
    bool through_propose = s_proposals == 1 && s_direct_writes == 0;
    return says && moved && through_propose && differences(&s_current, kept, control) == 0 && trial_pending() == confirms &&
           s_restarts == 1 && panel_nvs_byte_get("dtest", "resume", 0) == 1;
}

/* The boot after: dtest/resume read and erased; the test opens at once for a FREE change, after a kept verdict for a CONFIRM one. */
static bool resumed(bool confirms)
{
    confirm_boot_t step = boot();
    bool erased = panel_nvs_byte_get("dtest", "resume", 0) == 0;
    if (!confirms) {
        return erased && step == CONFIRM_BOOT_NOTHING && s_test_requested == DISPLAY_TEST_ALIGN;
    }
    bool waited = step == CONFIRM_BOOT_ASK && s_test_requested < 0;
    verdict(CONFIRM_KEPT);
    return erased && waited && s_test_requested == DISPLAY_TEST_ALIGN;
}

/* Every control on its bus, changed alone and applied: through propose, on trial exactly as FIELDS classes its field. */
static void check_classes(void)
{
    for (size_t index = 0; index < EXPECTED_COUNT; index++) {
        const expected_t *control = &EXPECTED[index];
        panel_config_t kept = board(home_bus(control), true);
        bool confirms = panel_setup_key_confirms(control->field);
        char what[160];
        fresh(kept);
        snprintf(what, sizeof(what), "%s (%s, %s in FIELDS): stored through propose only, %s, Apply says so, restarts", control->name,
                 control->field, confirms ? "CONFIRM" : "FREE", confirms ? "on trial" : "no trial");
        expect(applied_alone(control, &kept, confirms), what);
        snprintf(what, sizeof(what), "%s: the boot after reads and erases dtest/resume; the test opens %s", control->name,
                 confirms ? "only once the verdict keeps it" : "at once, nothing to confirm");
        expect(resumed(confirms), what);
    }
}

/* @req HW-198. The pick that turns dimming on where no board file states a rate: only on a GPIO backlight, the stored rate always among the picks. */
static void check_backlight_rates(void)
{
    fresh(board(PANEL_BUS_RGB, true));
    open_screen();
    expect(strstr(s_loaded, "\"label\":\"Off\"") && strstr(s_loaded, "\"label\":\"5000 Hz\"") && strstr(s_loaded, "\"value\":\"0\",\"on\""),
           "a GPIO backlight with no rate: Off, 1000, 5000 and 20000 Hz, Off selected");
    display_options_text(DISPLAY_OPTIONS_VERB ".choice.blhz", "7777");
    expect(strstr(s_loaded, "display_apply") == NULL, "a rate that was not offered is refused");
    panel_config_t typed = board(PANEL_BUS_RGB, true);
    typed.backlight_pwm_hz = 7777;
    fresh(typed);
    open_screen();
    expect(strstr(s_loaded, "\"label\":\"7777 Hz\"") && strstr(s_loaded, "\"value\":\"7777\",\"on\""), "a typed rate is among the picks and selected");
    panel_config_t expander = board(PANEL_BUS_RGB, true);
    snprintf(expander.expander, sizeof(expander.expander), "TCA9554");
    memset(expander.expander_pins, -1, sizeof(expander.expander_pins));
    expander.expander_pins[BOARD_IO_EXPANDER_BACKLIGHT] = 3;
    fresh(expander);
    open_screen();
    expect(!shown("blhz"), "an expander's backlight line has no dimming pick");
}

static void check_trial_paths(void)
{
    panel_config_t kept = board(PANEL_BUS_SPI, true);
    fresh(kept);
    open_screen();
    verb(DISPLAY_OPTIONS_VERB ".flag.mirror_x");
    verb(DISPLAY_OPTIONS_VERB ".apply");
    boot();
    confirm_boot_t step = boot();
    expect(step == CONFIRM_BOOT_REVERT && differences(&s_current, &kept, NULL) == 0 && s_test_requested < 0,
           "a restart before the verdict: the last confirmed configuration, and no test");
    fresh(kept);
    open_screen();
    verb(DISPLAY_OPTIONS_VERB ".flag.mirror_x");
    verb(DISPLAY_OPTIONS_VERB ".apply");
    boot();
    verdict(CONFIRM_REVERTED);
    expect(differences(&s_current, &kept, NULL) == 0 && s_test_requested < 0, "a reverted verdict: the last confirmed configuration, and no test");
    fresh(kept);
    verb(DISPLAY_OPTIONS_VERB ".flag.mirror_x");
    expect(s_proposals == 0 && !display_options_active(), "a pick with the screen closed moves nothing");
    fresh(kept);
    open_screen();
    verb(DISPLAY_OPTIONS_VERB ".flag.mirror_x");
    verb(DISPLAY_OPTIONS_VERB ".flag.mirror_x");
    expect(strstr(s_loaded, "display_apply") == NULL, "a pick flipped back offers no Apply");
    fresh(kept);
    boot();
    expect(s_test_requested < 0, "a boot this screen did not cause opens no test");
}

static void check_only_offered_fields(void)
{
    panel_config_t kept = board(PANEL_BUS_SPI, true);
    fresh(kept);
    open_screen();
    verb(DISPLAY_OPTIONS_VERB ".flag.invert");
    verb(DISPLAY_OPTIONS_VERB ".less.gap_y");
    s_current.width = 320;   /* a setup line arrives while the screen is open */
    s_current.mirror_y = true;
    verb(DISPLAY_OPTIONS_VERB ".apply");
    expect(s_current.width == 320 && s_current.mirror_y && s_current.invert && s_current.gap_y == 0,
           "Apply moves only the picks, onto what is stored now; no offset below 0");
}

/* The clock control's picks in megahertz, lowest first ("10 12 14 16"); "" where the screen shows none. */
static const char *picks(void)
{
    static char text[96];
    const char *at = strstr(s_loaded, "\"id\":\"display_pclk\"");
    const char *end = at ? strchr(at, ']') : NULL;
    size_t used = 0;
    text[0] = 0;
    while (at && (at = strstr(at, "\"value\":\"")) && at < end) {
        at += strlen("\"value\":\"");
        used += (size_t) snprintf(text + used, sizeof(text) - used, "%s%g", used ? " " : "", atoi(at) / 1e6);
    }
    return text;
}

/* The pick the control shows selected, in hertz; 0 with no control. */
static int selected_clock(void)
{
    const char *at = strstr(s_loaded, "\"id\":\"display_pclk\"");
    at = at ? strchr(at, ']') : NULL;
    at = at ? strstr(at, "\"value\":\"") : NULL;
    return at ? atoi(at + strlen("\"value\":\"")) : 0;
}

/* The screen as a fresh boot opens it, over what is stored now. */
static bool clock_shows(const char *want, int selected)
{
    display_options_close();
    open_screen();
    bool right = !strcmp(picks(), want) && selected_clock() == selected;
    if (!right) {
        printf("  picks \"%s\" selected %d, wanted \"%s\" selected %d\n", picks(), selected_clock(), want, selected);
    }
    return right;
}

/* Picks `frequency` on the open screen: staged only if the screen offered it. */
static void pick_clock(int frequency)
{
    char text[16];
    snprintf(text, sizeof(text), "%d", frequency);
    display_options_text(DISPLAY_OPTIONS_VERB ".choice.pclk", text);
}

/* One Apply of the clock as the glass sees it: picked on the screen, proposed through the one call and on trial, restarted, kept. */
static bool kept_clock(int frequency)
{
    int restarts = s_restarts, proposals = s_proposals;
    display_options_close();
    open_screen();
    pick_clock(frequency);
    verb(DISPLAY_OPTIONS_VERB ".apply");
    bool asked = s_proposals == proposals + 1 && s_direct_writes == 0 && trial_pending() && s_restarts == restarts + 1;
    boot();
    verdict(CONFIRM_KEPT);
    return asked && s_current.rgb.pclk_hz == frequency && !trial_pending();
}

/* Whether the clock `frequency`, picked on a screen over `config`, is staged: Apply is offered. */
static bool clock_staged(panel_config_t config, int frequency)
{
    fresh(config);
    open_screen();
    pick_clock(frequency);
    return strstr(s_loaded, "display_apply") != NULL;
}

/* An rgb board stored with `frequency`: `id` decides the clock its board file gives, 0 for an id no file has. */
static panel_config_t clocked(const char *id, int frequency)
{
    panel_config_t config = board(PANEL_BUS_RGB, false);
    snprintf(config.id, sizeof(config.id), "%s", id);
    config.rgb.pclk_hz = frequency;
    return config;
}

#define SMART_86 "waveshare-esp32-s3-smart-86-box"   /* its board file's clock is 16 MHz and states no minimum, the 4848S040C's 12.5 */
#define BOARD_4848 "esp32-4848s040c"
#define NO_CLOCK "bench-3"

static void check_clock_unstated(void);
static void check_clock_minimum(void);

static void check_clock(void)
{
    panel_config_t config = clocked(SMART_86, 16000000);
    fresh(config);
    expect(clock_shows("", 0) && !shown("pclk"), "a 16 MHz board that states no minimum: its own clock is the only pick, so no clock control");
    expect(!clock_staged(config, 12000000) && !clock_staged(config, 18000000), "and no clock is taken, below or above it");
    check_clock_unstated();
}

/* The board files state no minimum: each offers its own clock, and a stored lower one the way up to it. */
static void check_clock_unstated(void)
{
    panel_config_t config = clocked(SMART_86, 12000000);
    fresh(config);
    expect(clock_shows("12 16", 12000000) && clock_staged(config, 16000000) && !clock_staged(config, 14000000),
           "12 MHz stored on it (an older image's pick): shown, and the way up to 16, nothing between");
    config = clocked(BOARD_4848, 10000000);
    fresh(config);
    expect(clock_shows("10 12.5", 10000000) && clock_staged(config, 12500000), "a 12.5 MHz board stored at 10: its own clock is the way up");
    config = clocked(SMART_86, 20000000);
    fresh(config);
    expect(clock_shows("16 20", 20000000) && !clock_staged(config, 18000000), "20 MHz stored above the 16 MHz board: the only pick above it");
    config = clocked(NO_CLOCK, 16000000);
    fresh(config);
    expect(clock_shows("", 0) && !shown("pclk"), "a board with no clock of its file: the stored one is the top, one pick, no control");
}

/* A stated minimum of 12 MHz under a 16 MHz board. */
static void check_clock_minimum(void)
{
    panel_config_t config = clocked(BENCH_MIN, 16000000);
    fresh(config);
    expect(clock_shows("12 14 16", 16000000), "a stated minimum of 12 on a 16 MHz board: picks 12 14 16, 16 selected");
    display_options_text(DISPLAY_OPTIONS_VERB ".choice.bb", "6");
    expect(strstr(s_loaded, "display_apply") == NULL && !clock_staged(config, 18000000) && !clock_staged(config, 10000000) &&
           !clock_staged(config, 8000000), "a clock above the board's, under its minimum, or bounce lines not offered: refused");
    fresh(config);
    expect(kept_clock(14000000) && kept_clock(12000000), "16 down to 14 and to the minimum 12 MHz: each one Apply, on trial, kept");
    expect(clock_shows("12 14 16", 12000000), "at the minimum: the control is still there, 12 selected");
    expect(kept_clock(14000000) && kept_clock(16000000) && clock_shows("12 14 16", 16000000), "12 up to 14 and to 16: each one Apply, on trial, kept");
    config = clocked(BENCH_MIN, 6000000);
    fresh(config);
    expect(clock_shows("6 12 14 16", 6000000) && !clock_staged(config, 8000000), "6 MHz stored under the minimum: shown, and the way up; nothing between");
    config = clocked(BENCH_MIN, 20000000);
    fresh(config);
    expect(clock_shows("12 14 16 20", 20000000) && !clock_staged(config, 18000000), "20 MHz stored above the board's: the only pick above it");
    config = clocked(BENCH_MIN, 16000000);
    fresh(config);
    open_screen();
    pick_clock(12000000);
    expect(!strcmp(picks(), "12 14 16") && selected_clock() == 12000000, "a pick is staged and selected; the picks stay where the stored 16 MHz put them");
}

/* A minimum of 8 MHz is five rungs to a 16 MHz board: the window of four picks follows the stored clock. */
static void check_clock_window(void)
{
    panel_config_t config = clocked("bench-wide", 16000000);
    fresh(config);
    expect(clock_shows("10 12 14 16", 16000000), "8 to 16 MHz, 16 stored: the window shows the top four");
    expect(kept_clock(10000000) && kept_clock(8000000), "16 down to 10 and to 8 MHz: each one Apply, on trial, kept");
    expect(clock_shows("8 10 12 14", 8000000), "at the minimum 8: the window starts there");
    expect(kept_clock(14000000) && kept_clock(16000000) && clock_shows("10 12 14 16", 16000000), "8 up to 14 and to 16 MHz: each one Apply, on trial, kept");
    config = clocked("bench-wide", 11000000);
    fresh(config);
    expect(clock_shows("10 11 12 14", 11000000), "11 MHz stored, off the ladder: among the picks and selected");
    config = clocked("bench-odd", 10000000);
    fresh(config);
    expect(clock_shows("8 10 12 12.5", 10000000) && clock_staged(config, 12500000), "a 12.5 MHz board lowered to 10: its own clock is the last pick and can be chosen");
}

/* An id as other spellings of it reach the store (HW-158): the board's clock is found, so a panel stored low can still climb. */
static void check_clock_ids(void)
{
    static const char *const SPELLINGS[] = {"Waveshare_ESP32_S3_Smart_86_Box", "waveshare_esp32_s3_smart_86_box", "WAVESHARE-ESP32-S3-SMART-86-BOX"};
    static const char *const OTHER_BOARDS[] = {"dis08070h-2", "waveshare-p4-7b", "dis0807"};   /* a longer id, one that starts alike, a shorter one */
    int found = 0, refused = 0;
    for (size_t spelling = 0; spelling < sizeof(SPELLINGS) / sizeof(SPELLINGS[0]); spelling++) {
        fresh(clocked(SPELLINGS[spelling], 8000000));
        found += clock_shows("8 16", 8000000);
    }
    expect(found == 3, "the 86 box's id in other letter case or with _ for -: its clock is found");
    for (size_t other = 0; other < sizeof(OTHER_BOARDS) / sizeof(OTHER_BOARDS[0]); other++) {
        fresh(clocked(OTHER_BOARDS[other], 8000000));
        refused += clock_shows("", 0);
    }
    expect(refused == 3, "an id that only begins like a board's, or is longer or shorter: another board, no clock of its own");
}

/* A raise on trial that gets no verdict, or a reverted one: the last confirmed clock, and the row still offers the way up. */
static void check_clock_unconfirmed(void)
{
    panel_config_t kept = clocked(BENCH_MIN, 12000000);
    fresh(kept);
    open_screen();
    pick_clock(14000000);
    verb(DISPLAY_OPTIONS_VERB ".apply");
    boot();
    confirm_boot_t step = boot();
    expect(step == CONFIRM_BOOT_REVERT && s_current.rgb.pclk_hz == 12000000 && clock_shows("12 14 16", 12000000),
           "12 raised to 14 and restarted with no verdict: back at the confirmed 12 MHz, the row still shown");
    fresh(kept);
    open_screen();
    pick_clock(14000000);
    verb(DISPLAY_OPTIONS_VERB ".apply");
    boot();
    verdict(CONFIRM_REVERTED);
    expect(s_current.rgb.pclk_hz == 12000000 && clock_shows("12 14 16", 12000000), "12 raised to 14 and reverted by the glass: back at 12 MHz, the row still shown");
}

static void check_hand_over(void)
{
    fresh(board(PANEL_BUS_SPI, true));
    boot();
    expect(s_settings_hook == display_options_request, "the test's Settings control opens this screen");
    s_test_up = true;
    s_settings_hook();
    display_options_service();
    expect(s_test_stops == 1 && !display_options_active(), "from the test: its overlay closes first");
    display_options_service();
    expect(display_options_active() && s_overlay_up && s_sheet_hides == 1, "and the screen opens a pass later");
    verb(DISPLAY_OPTIONS_VERB ".test");
    expect(!display_options_active() && !s_overlay_up && s_test_requested < 0, "Test closes the screen");
    display_options_service();
    expect(s_test_requested == DISPLAY_TEST_ALIGN, "and asks for the test a pass later");
    open_screen();
    verb(DISPLAY_OPTIONS_VERB ".close");
    s_checking = true;
    open_screen();
    expect(!display_options_active() && !s_overlay_up, "a board-settings check on the glass: the screen does not open over it");
    s_checking = false;
    open_screen();
    verb(DISPLAY_OPTIONS_VERB ".close");
    expect(!display_options_active() && !s_overlay_up, "Close leaves");
    expect(s_direct_writes == 0, "opening, picking and leaving wrote nothing");
    panel_nvs_byte_set("panel", "invert", 1);
    expect(s_direct_writes == 1, "the watcher sees a write outside propose (it can fail)");
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--document")) {
        fresh(board((panel_bus_t) atoi(argv[2]), true));
        s_dims = true;
        open_screen();
        verb(DISPLAY_OPTIONS_VERB ".flag.invert");
        puts(s_loaded);
        return 0;
    }
    check_presence();
    check_classes();
    check_backlight_rates();
    check_trial_paths();
    check_only_offered_fields();
    check_clock();
    check_clock_minimum();
    check_clock_window();
    check_clock_ids();
    check_clock_unconfirmed();
    check_hand_over();
    printf("test_display_options: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
