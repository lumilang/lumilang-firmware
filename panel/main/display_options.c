/* @req UI-119 @req UI-20 @req HW-197 @req HW-198 */
#include "display_options.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io.h"
#include "board_io_id.h"
#include "board_io_orient.h"
#include "board_keys.h"
#include "display_test.h"
#include "esp_log.h"
#include "lumilang.h"
#include "panel_backlight.h"
#include "panel_outputs_esp.h"

#define RESUME_SPACE "dtest"
#define RESUME_KEY "resume"
#define SOURCE "display"              /* the trial's source: a change after the first setup (HW-144) */
#define CLOCK_STEP_HZ 2000000
#define CHOICES_MOST 4                /* one row of a segmented control on the narrowest rgb glass, 4 inches */
#define BUS(bus) (1u << (bus))
#define CONTROLLER_BUSES (BUS(PANEL_BUS_SPI) | BUS(PANEL_BUS_I80) | BUS(PANEL_BUS_QSPI))
#define COLOUR_BUSES (CONTROLLER_BUSES | BUS(PANEL_BUS_RGB) | BUS(PANEL_BUS_DSI))

static const char *TAG = "display";

typedef enum { CONTROL_FLAG, CONTROL_STEP, CONTROL_CHOICE } control_kind_t;

/* `field` is the setup line's key, whose class (HW-143) decides the trial; `name` is unique: gap has two. */
typedef struct {
    const char *field, *name, *label;
    control_kind_t kind;
    unsigned buses;
    size_t offset;   /* a bool for a flag, else an int */
} control_t;

static const control_t CONTROLS[] = {
    {"swap_xy", "swap_xy", "Swap picture and touch axes", CONTROL_FLAG, COLOUR_BUSES, offsetof(panel_config_t, swap_xy)},
    {"mirror_x", "mirror_x", "Mirror picture and touch left-right", CONTROL_FLAG, COLOUR_BUSES, offsetof(panel_config_t, mirror_x)},
    {"mirror_y", "mirror_y", "Mirror picture and touch up-down", CONTROL_FLAG, COLOUR_BUSES, offsetof(panel_config_t, mirror_y)},
    {"invert", "invert", "Invert colours", CONTROL_FLAG, CONTROLLER_BUSES, offsetof(panel_config_t, invert)},
    {"bgr", "bgr", "Swap red and blue", CONTROL_FLAG, CONTROLLER_BUSES | BUS(PANEL_BUS_DSI), offsetof(panel_config_t, bgr)},
    {"swap_bytes", "swap_bytes", "Swap the bytes of a pixel", CONTROL_FLAG, CONTROLLER_BUSES, offsetof(panel_config_t, swap_bytes)},
    {"gap", "gap_x", "Picture offset x", CONTROL_STEP, CONTROLLER_BUSES, offsetof(panel_config_t, gap_x)},
    {"gap", "gap_y", "Picture offset y", CONTROL_STEP, CONTROLLER_BUSES, offsetof(panel_config_t, gap_y)},
    {"bl_low", "bl_low", "Backlight on when its pin is low", CONTROL_FLAG, COLOUR_BUSES,
     offsetof(panel_config_t, backlight_active_low)},
    {"blhz", "blhz", "Backlight dimming", CONTROL_CHOICE, COLOUR_BUSES, offsetof(panel_config_t, backlight_pwm_hz)},
    {"rgbrst", "rgbrst", "Restart on vsync", CONTROL_FLAG, BUS(PANEL_BUS_RGB), offsetof(panel_config_t, rgb.restart_vsync)},
    {"bb", "bb", "Bounce lines", CONTROL_CHOICE, BUS(PANEL_BUS_RGB), offsetof(panel_config_t, rgb.bb_lines)},
    {"rgb", "pclk", "Pixel clock", CONTROL_CHOICE, BUS(PANEL_BUS_RGB), offsetof(panel_config_t, rgb.pclk_hz)},
};
#define CONTROL_COUNT (sizeof(CONTROLS) / sizeof(CONTROLS[0]))

static const int BOUNCE_LINES[] = {0, 4, 8};
static const int BACKLIGHT_RATES[CHOICES_MOST] = {0, 1000, 5000, 20000};   /* hertz; 0 is the switch. Any rate is a try the glass confirms (HW-198) */

/* Heap while the screen is up: what NVS held at opening, and the picks staged over it. */
typedef struct {
    panel_config_t stored, staged;
} screen_t;

static screen_t *s_screen;
static volatile bool s_open_asked, s_test_asked;   /* acted on a pass later, once the overlay before is deleted */
static bool s_resume_on_kept;

/* ---- the options ---------------------------------------------------------------------------------------------- */

static bool *flag_of(panel_config_t *config, const control_t *control)
{
    return (bool *) ((char *) config + control->offset);
}

static int *number_of(panel_config_t *config, const control_t *control)
{
    return (int *) ((char *) config + control->offset);
}

/* A stored id may spell the board's id another way (HW-158): the shared comparison finds its row. */
static int board_clock_of(const char *id, int fallback, int *lowest)
{
    *lowest = fallback;   /* @req HW-197: only a stated minimum goes under the board's clock */
    for (const board_clock_t *row = BOARD_CLOCKS; row->board; row++) {
        if (board_io_id_equal(row->board, id)) {
            *lowest = row->pclk_min_hz > 0 ? row->pclk_min_hz : row->pclk_hz;
            return row->pclk_hz;
        }
    }
    return fallback;
}

/* The picks come from the stored clock, not the staged one, or a tap would move the window from under the finger. */
static int clock_choices(const screen_t *screen, int choices[CHOICES_MOST])
{
    int stored = screen->stored.rgb.pclk_hz, lowest, top = board_clock_of(screen->stored.id, stored, &lowest), limit = top > stored ? top : stored;
    int rung = lowest < limit ? lowest : limit, pick = 0, count = 0;   /* rung: the next step, then the board's clock, then a stored clock above it */
    for (;;) {
        pick = stored > pick && stored < rung ? stored : rung;
        if (count == CHOICES_MOST) {
            for (int slot = 1; slot < CHOICES_MOST; slot++) {
                choices[slot - 1] = choices[slot];
            }
            count--;
        }
        choices[count++] = pick;
        if (pick >= limit || (count == CHOICES_MOST && choices[CHOICES_MOST - 2] > stored)) {
            return count;
        }
        if (pick >= rung) {
            rung = rung >= top ? limit : top - rung > CLOCK_STEP_HZ ? rung + CLOCK_STEP_HZ : top;
        }
    }
}

/* The rates, with a stored rate none of them is (a typed setup line) in the last place. */
static int rate_choices(const screen_t *screen, int choices[CHOICES_MOST])
{
    memcpy(choices, BACKLIGHT_RATES, sizeof(BACKLIGHT_RATES));
    int stored = screen->stored.backlight_pwm_hz;
    bool listed = false;
    for (int choice = 0; choice < CHOICES_MOST; choice++) {
        listed = listed || choices[choice] == stored;
    }
    choices[CHOICES_MOST - 1] = listed ? choices[CHOICES_MOST - 1] : stored;
    return CHOICES_MOST;
}

static int choices_of(const screen_t *screen, const control_t *control, int choices[CHOICES_MOST])
{
    if (control->offset == offsetof(panel_config_t, backlight_pwm_hz)) {
        return rate_choices(screen, choices);
    }
    if (strcmp(control->name, "pclk")) {
        memcpy(choices, BOUNCE_LINES, sizeof(BOUNCE_LINES));
        return (int) (sizeof(BOUNCE_LINES) / sizeof(BOUNCE_LINES[0]));
    }
    return clock_choices(screen, choices);
}

/* On this board's bus, with what the field acts on: a backlight pin for its polarity, a second pick for the clock. */
static bool control_present(const screen_t *screen, const control_t *control)
{
    const panel_config_t *config = &screen->stored;
    if (config->bus < PANEL_BUS_SPI || config->bus > PANEL_BUS_QSPI || !(control->buses & BUS(config->bus))) {
        return false;
    }
    bool pin = config->sig[panel_backlight_slot(config->bus)] >= 0;
    if (control->offset == offsetof(panel_config_t, backlight_active_low)) {
        return pin;
    }
    if (control->offset == offsetof(panel_config_t, backlight_pwm_hz)) {   /* a GPIO backlight, not an expander's line or an emissive glass */
        return pin && !(config->expander[0] && config->expander_pins[BOARD_IO_EXPANDER_BACKLIGHT] >= 0);
    }
    int choices[CHOICES_MOST];
    return control->kind != CONTROL_CHOICE || choices_of(screen, control, choices) > 1;
}

static bool control_changed(screen_t *screen, const control_t *control)
{
    return control->kind == CONTROL_FLAG ? *flag_of(&screen->staged, control) != *flag_of(&screen->stored, control)
                                         : *number_of(&screen->staged, control) != *number_of(&screen->stored, control);
}

/* How many staged picks differ from storage, and whether one of them asks the glass. */
static int changes(screen_t *screen, bool *asks)
{
    int count = 0;
    *asks = false;
    for (size_t index = 0; index < CONTROL_COUNT; index++) {
        if (control_present(screen, &CONTROLS[index]) && control_changed(screen, &CONTROLS[index])) {
            count++;
            *asks = *asks || panel_setup_key_confirms(CONTROLS[index].field);
        }
    }
    return count;
}

static const control_t *control_named(const char *name, control_kind_t kind)
{
    for (size_t index = 0; index < CONTROL_COUNT; index++) {
        if (CONTROLS[index].kind == kind && !strcmp(CONTROLS[index].name, name)) {
            return &CONTROLS[index];
        }
    }
    return NULL;
}

/* ---- the document --------------------------------------------------------------------------------------------- */

/* `text` NULL counts: the first pass sizes the buffer the second writes. */
typedef struct {
    char *text;
    size_t size, used;
} page_t;

static void put(page_t *page, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    bool room = page->text && page->used < page->size;
    int wrote = vsnprintf(room ? page->text + page->used : NULL, room ? page->size - page->used : 0, format, arguments);
    va_end(arguments);
    page->used += wrote > 0 ? (size_t) wrote : 0;
}

static void go_button(page_t *page, const char *name, const char *width, const char *text)
{
    put(page, ",{\"type\":\"button\",\"id\":\"display_%s\",\"width\":\"%s\",\"height\":\"7mm\",\"class\":\"go\",\"text\":\"%s\","
        "\"on\":{\"tap\":{\"emit\":\"" DISPLAY_OPTIONS_VERB ".%s\"}}}", name, width, text, name);
}

static void header(page_t *page)
{
    put(page, "{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\",\"justify\":\"space-between\",\"children\":["
        "{\"type\":\"label\",\"id\":\"display_title\",\"text\":\"Display\",\"class\":\"h\"}");
    go_button(page, "test", "14mm", "Test");
    go_button(page, "close", "14mm", "Close");
    put(page, "]}");
}

/* UI-115's field and verb, so a turn goes through ui_settings.c's panel_orient_apply() and the glass's confirmation. */
static void rotation(page_t *page)
{
    board_io_orientation_t now;
    if (!panel_orient_live_capable() || !panel_orient_state(&now)) {
        return;
    }
    put(page, ",{\"type\":\"col\",\"width\":\"fill\",\"align\":\"start\",\"gap\":\"0.3mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"Turn the picture\",\"class\":\"k\"},"
        "{\"type\":\"input\",\"id\":\"display_rot\",\"kind\":\"segmented\",\"width\":\"fill\",\"height\":\"7mm\","
        "\"options\":[\"0\",\"90\",\"180\",\"270\"],\"value\":\"%d\",\"on\":{\"submit\":\"" SETTINGS_VERB_ROTATE "\"}}]}", now.degrees);
}

/* UI-120's slider and verb: the level and its floor are panel_backlight.c's. Label left, a box right: no drag starts in an edge swipe. */
static void brightness(page_t *page)
{
    if (!panel_backlight_dims()) {
        return;
    }
    put(page, ",{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"Brightness\",\"class\":\"k\"},{\"type\":\"slider\",\"id\":\"display_bright\",\"grow\":1,\"height\":\"7mm\",\"value\":%d,"
        "\"on\":{\"change\":{\"emit\":\"" SETTINGS_VERB_BRIGHTNESS "\"}}},{\"type\":\"box\",\"width\":\"4.5mm\",\"height\":\"1mm\"}]}",
        panel_backlight_level());
}

static const char *staged_mark(screen_t *screen, const control_t *control)
{
    return control_changed(screen, control) ? " (new)" : "";
}

/* One button a row, its text the state: two objects where a label pair costs five, for the 32 KB pool. */
static void flag_row(page_t *page, screen_t *screen, const control_t *control)
{
    put(page, ",{\"type\":\"button\",\"id\":\"display_%s\",\"width\":\"fill\",\"height\":\"7mm\",\"class\":\"row\","
        "\"text\":\"%s: %s%s\",\"on\":{\"tap\":{\"emit\":\"" DISPLAY_OPTIONS_VERB ".flag.%s\"}}}", control->name, control->label,
        *flag_of(&screen->staged, control) ? "on" : "off", staged_mark(screen, control), control->name);
}

static void step_button(page_t *page, const control_t *control, const char *direction, const char *text)
{
    put(page, ",{\"type\":\"button\",\"id\":\"display_%s_%s\",\"width\":\"10mm\",\"height\":\"7mm\",\"class\":\"go\",\"text\":\"%s\","
        "\"on\":{\"tap\":{\"emit\":\"" DISPLAY_OPTIONS_VERB ".%s.%s\"}}}", control->name, direction, text, direction, control->name);
}

static void step_row(page_t *page, screen_t *screen, const control_t *control)
{
    put(page, ",{\"type\":\"row\",\"width\":\"fill\",\"align\":\"center\",\"gap\":\"1mm\",\"children\":["
        "{\"type\":\"label\",\"id\":\"display_%s\",\"grow\":1,\"text\":\"%s: %d%s\",\"class\":\"v\"}", control->name, control->label,
        *number_of(&screen->staged, control), staged_mark(screen, control));
    step_button(page, control, "less", "-");
    step_button(page, control, "more", "+");
    put(page, "]}");
}

/* A clock pick names megahertz to a tenth; its value is the hertz. */
static void choice_row(page_t *page, screen_t *screen, const control_t *control)
{
    int choices[CHOICES_MOST], count = choices_of(screen, control, choices);
    bool clock = control->offset == offsetof(panel_config_t, rgb.pclk_hz), rates = control->offset == offsetof(panel_config_t, backlight_pwm_hz);
    put(page, ",{\"type\":\"col\",\"width\":\"fill\",\"align\":\"start\",\"gap\":\"0.3mm\",\"children\":["
        "{\"type\":\"label\",\"text\":\"%s%s\",\"class\":\"k\"},{\"type\":\"input\",\"id\":\"display_%s\",\"kind\":\"segmented\","
        "\"width\":\"fill\",\"height\":\"7mm\",\"options\":[", control->label, staged_mark(screen, control), control->name);
    for (int choice = 0; choice < count; choice++) {
        int millions = choices[choice] / 1000000, tenths = choices[choice] / 100000 % 10;
        put(page, choice ? "," : "");
        if (rates) {
            char label[12] = "Off";
            if (choices[choice]) {
                snprintf(label, sizeof label, "%d Hz", choices[choice]);
            }
            put(page, "{\"value\":\"%d\",\"label\":\"%s\"}", choices[choice], label);
        } else if (!clock) {
            put(page, "\"%d\"", choices[choice]);
        } else if (tenths) {
            put(page, "{\"value\":\"%d\",\"label\":\"%d.%d MHz\"}", choices[choice], millions, tenths);
        } else {
            put(page, "{\"value\":\"%d\",\"label\":\"%d MHz\"}", choices[choice], millions);
        }
    }
    put(page, "],\"value\":\"%d\",\"on\":{\"submit\":\"" DISPLAY_OPTIONS_VERB ".choice.%s\"}}]}", *number_of(&screen->staged, control),
        control->name);
}

static void apply_button(page_t *page, screen_t *screen)
{
    bool asks;
    if (changes(screen, &asks) == 0) {
        return;
    }
    go_button(page, "apply", "fill", asks ? "Apply, restart and confirm" : "Apply and restart");
}

static void controls(page_t *page, screen_t *screen)
{
    for (size_t index = 0; index < CONTROL_COUNT; index++) {
        const control_t *control = &CONTROLS[index];
        if (!control_present(screen, control)) {
            continue;
        }
        if (control->kind == CONTROL_FLAG) {
            flag_row(page, screen, control);
        } else if (control->kind == CONTROL_STEP) {
            step_row(page, screen, control);
        } else {
            choice_row(page, screen, control);
        }
    }
}

/* The opening and closing literals alone are valid JSON (glyphcheck reads them); every item after the header writes its comma. */
static void write_document(page_t *page, screen_t *screen)
{
    put(page, "{\"lumilang\":1,\"id\":\"display\",\"classes\":{\"h\":{\"font\":\"title\",\"color\":\"fg\"},"
        "\"k\":{\"font\":\"label\",\"color\":\"muted\"},\"v\":{\"font\":\"label\",\"color\":\"fg\"},"
        "\"row\":{\"background-color\":\"surface-1\",\"border-radius\":\"1mm\",\"padding\":4},"
        "\"go\":{\"background-color\":\"accent\",\"border-radius\":\"1mm\",\"color\":\"on-accent\"}},"
        "\"root\":{\"type\":\"col\",\"id\":\"display_screen\",\"width\":\"100%%\",\"height\":\"100%%\",\"padding\":\"0.5mm\","
        "\"scroll\":\"y\",\"gap\":\"2mm\",\"style\":{\"background-color\":\"bg\"},\"children\":[");
    header(page);
    rotation(page);
    brightness(page);
    controls(page, screen);
    apply_button(page, screen);
    put(page, "]}}");
}

/* The screen as staged now; false, with one log line, when it could not be written or lumilang refused it. */
static bool show(void)
{
    page_t page = {0};
    write_document(&page, s_screen);
    for (int attempt = 0; attempt < 2 && page.used >= page.size; attempt++) {   /* a level moved between passes: once more */
        free(page.text);
        page.size = page.used + 1;
        page.text = malloc(page.size);
        page.used = 0;
        if (page.text) {
            write_document(&page, s_screen);
        }
    }
    if (!page.text || page.used >= page.size) {
        ESP_LOGW(TAG, "the display options could not be written (%u B)", (unsigned) page.size);
        free(page.text);
        return false;
    }
    lumilang_report_t report;
    lumilang_err_t result = lumilang_overlay_load("display_options", page.text, NULL, &report);
    free(page.text);
    if (result != LUMILANG_OK) {
        ESP_LOGW(TAG, "lumilang refused the display options (%s)", lumilang_err_name(result));
    }
    return result == LUMILANG_OK;
}

/* ---- open, pick, apply ---------------------------------------------------------------------------------------- */

bool display_options_active(void)
{
    return s_screen != NULL;
}

bool display_options_available(void)
{
    if (!display_test_available(panel_display_is_epd())) {
        return false;
    }
    panel_config_t *config = malloc(sizeof(*config));
    bool stored = config && panel_config_load(config) == ESP_OK;
    free(config);
    return stored;
}

void display_options_request(void)
{
    s_open_asked = true;
}

void display_options_close(void)
{
    if (s_screen) {
        lumilang_overlay_close();
        free(s_screen);
        s_screen = NULL;
    }
}

static void open_screen(void)
{
    if (s_screen) {
        return;
    }
    s_screen = malloc(sizeof(*s_screen));
    if (!s_screen || panel_config_load(&s_screen->stored) != ESP_OK) {
        ESP_LOGW(TAG, "the display options need a stored configuration");
        free(s_screen);
        s_screen = NULL;
        return;
    }
    s_screen->staged = s_screen->stored;
    if (!show()) {
        free(s_screen);
        s_screen = NULL;
        return;
    }
    ui_settings_hide();
}

void display_options_service(void)
{
    if (s_test_asked) {
        s_test_asked = false;
        display_test_request(DISPLAY_TEST_ALIGN);
    }
    if (!s_open_asked) {
        return;
    }
    if (panel_confirm_showing()) {
        s_open_asked = false;
        ESP_LOGW(TAG, "the display options do not open over a board-settings check");
        return;
    }
    if (display_test_active()) {
        display_test_stop();   /* its overlay goes on the next LVGL pass; the screen opens after that */
        return;
    }
    s_open_asked = false;
    open_screen();
}

void display_options_turned(void)
{
    if (s_screen && !show()) {
        display_options_close();
    }
}

/* Only the fields this screen offers move, onto what is stored now: a line sent while it was open stays. */
static void apply(void)
{
    panel_config_t *proposal = malloc(sizeof(*proposal));
    if (!proposal || panel_config_load(proposal) != ESP_OK) {
        ESP_LOGE(TAG, "the stored configuration could not be read: nothing applied");
        free(proposal);
        return;
    }
    for (size_t index = 0; index < CONTROL_COUNT; index++) {
        const control_t *control = &CONTROLS[index];
        if (control_changed(s_screen, control)) {
            size_t size = control->kind == CONTROL_FLAG ? sizeof(bool) : sizeof(int);
            memcpy((char *) proposal + control->offset, (const char *) &s_screen->staged + control->offset, size);
        }
    }
    esp_err_t outcome = panel_settings_propose(proposal, SOURCE, false);
    free(proposal);
    if (outcome != ESP_OK) {
        ESP_LOGE(TAG, "the display options were not stored (%s)", esp_err_to_name(outcome));
        return;
    }
    panel_nvs_byte_set(RESUME_SPACE, RESUME_KEY, 1);
    ESP_LOGW(TAG, "restarting into the applied display options");
    panel_restart_planned();
}

static void offset_step(const char *name, int by)
{
    const control_t *control = control_named(name, CONTROL_STEP);
    if (control) {
        int *value = number_of(&s_screen->staged, control);
        *value = *value + by < 0 ? 0 : *value + by;
    }
}

/* The action after DISPLAY_OPTIONS_VERB's dot, on an open screen. */
static void act(const char *action)
{
    if (!strcmp(action, "close")) {
        display_options_close();
        return;
    }
    if (!strcmp(action, "test")) {
        display_options_close();
        s_test_asked = true;
        return;
    }
    if (!strcmp(action, "apply")) {
        apply();
        return;
    }
    const control_t *flag = !strncmp(action, "flag.", 5) ? control_named(action + 5, CONTROL_FLAG) : NULL;
    if (flag) {
        *flag_of(&s_screen->staged, flag) = !*flag_of(&s_screen->staged, flag);
    } else if (!strncmp(action, "less.", 5) || !strncmp(action, "more.", 5)) {
        offset_step(action + 5, action[0] == 'm' ? 1 : -1);
    }
    display_options_turned();
}

/* The text after DISPLAY_OPTIONS_VERB and its dot, or NULL for another verb; "" for the verb itself. */
static const char *action_of(const char *verb)
{
    size_t length = strlen(DISPLAY_OPTIONS_VERB);
    if (!verb || strncmp(verb, DISPLAY_OPTIONS_VERB, length) || (verb[length] && verb[length] != '.')) {
        return NULL;
    }
    return verb[length] ? verb + length + 1 : "";
}

bool display_options_event(const char *verb)
{
    const char *action = action_of(verb);
    if (!action) {
        return false;
    }
    if (!*action) {
        display_options_request();
    } else if (s_screen) {
        act(action);
    }
    return true;
}

/* A segmented pick: one of the choices the screen offered, or nothing moves. */
bool display_options_text(const char *verb, const char *pick)
{
    const char *action = action_of(verb);
    if (!action || strncmp(action, "choice.", 7)) {
        return false;
    }
    const control_t *control = control_named(action + 7, CONTROL_CHOICE);
    int choices[CHOICES_MOST], count = s_screen && control && pick ? choices_of(s_screen, control, choices) : 0;
    for (int choice = 0; choice < count; choice++) {
        char text[12];
        snprintf(text, sizeof(text), "%d", choices[choice]);
        if (!strcmp(text, pick)) {
            *number_of(&s_screen->staged, control) = choices[choice];
        }
    }
    display_options_turned();
    return true;
}

/* ---- after the restart ---------------------------------------------------------------------------------------- */

static void resume_after_kept(void)
{
    if (s_resume_on_kept) {
        s_resume_on_kept = false;
        display_test_request(DISPLAY_TEST_ALIGN);
    }
}

void display_options_boot(confirm_boot_t step)
{
    bool resume = panel_nvs_byte_get(RESUME_SPACE, RESUME_KEY, 0) != 0;
    if (resume) {
        panel_nvs_erase(RESUME_SPACE, RESUME_KEY);
    }
    s_resume_on_kept = resume && step == CONFIRM_BOOT_ASK;
    if (resume && step == CONFIRM_BOOT_NOTHING) {
        display_test_request(DISPLAY_TEST_ALIGN);   /* a FREE-only change: stored, nothing to confirm */
    }
    screen_confirm_on_kept(resume_after_kept);
    display_test_set_settings_hook(display_options_request);
    panel_confirm_hang_proof();
}
