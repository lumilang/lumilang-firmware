/* The display test's behaviour with lumilang and the panel faked: which document it loads and when, what each verb, key and
 * clock step does, who may open it. A line "FAIL" and exit 1 on any miss. `--document MODE WIDTH HEIGHT SHAPE [strip]
 * [phase=N] [dpi=N]` prints a mode's document for the renderer; `--letter WIDTH HEIGHT` the F's rectangles, one "x y width height" a line.
 * @req UI-118 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_letter.h"
#include "display_test.h"
#include "esp_log.h"
#include "lumilang.h"
#include "panel.h"

esp_log_level_t host_log_level = ESP_LOG_ERROR;   /* the shim's logger reads it; host_shim.c is not linked */

#define PHASE_TEST_MS 4000   /* display_test.c's PHASE_MS */

/* ---- lumilang and the panel, faked ------------------------------------------------------------------------------- */

static char loaded[32768];
static int loads, closes, settings_hidden, hook_calls, keypads_present;
static bool overlay_up, refuse_next, pointer_present, screen_round, checking;
static int screen_width = 480, screen_height = 480, screen_dpi = 160;

bool panel_confirm_showing(void)
{
    return checking;
}

lumilang_screen_t lumilang_screen(void)
{
    return (lumilang_screen_t) {.dpi = screen_dpi, .shape = screen_round ? "round" : "rect"};
}

bool lumilang_display_size(int *width, int *height)
{
    *width = screen_width;
    *height = screen_height;
    return true;
}

lumilang_err_t lumilang_overlay_load(const char *name, const char *doc_json, const char *state_json, lumilang_report_t *report)
{
    (void) state_json;
    memset(report, 0, sizeof(*report));
    loads++;
    if (refuse_next) {
        refuse_next = overlay_up = false;
        return LUMILANG_ERR_NO_MEM;
    }
    snprintf(loaded, sizeof(loaded), "%s", doc_json);
    overlay_up = !strcmp(name, "display_test");
    return LUMILANG_OK;
}

void lumilang_overlay_close(void)
{
    closes++;
    overlay_up = false;
}

const char *lumilang_err_name(lumilang_err_t code)   // namecheck: ok lumilang.h's name, faked
{
    return code == LUMILANG_ERR_NO_MEM ? "LUMILANG_ERR_NO_MEM" : "other";
}

void panel_input_devices(bool *pointer, int *keypads)
{
    *pointer = pointer_present;
    *keypads = keypads_present;
}

void ui_settings_hide(void)
{
    settings_hidden++;
}

/* ---- the clock ------------------------------------------------------------------------------------------------ */

static int failures;
static uint32_t clock_ms = 1000;
static wake_t wake;

static void expect(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static void advance(uint32_t milliseconds)
{
    for (uint32_t spent = 0; spent < milliseconds; spent += 5) {
        clock_ms += 5;
        display_test_service(&wake, clock_ms);
    }
}

static bool shows(const char *text)
{
    return strstr(loaded, text) != NULL;
}

static bool strip_up(void)
{
    return shows("\"id\":\"display_test_strip\"");
}

/* The strip's centre, in percent of the height, as the document places it. */
static double strip_centre(void)
{
    const char *at = strstr(loaded, "\"id\":\"display_test_strip\"");
    at = at ? strstr(at, "\"at\":[50,") : NULL;
    return at ? atof(at + strlen("\"at\":[50,")) : -1;
}

static void finish_test(void)
{
    display_test_stop();
    advance(20);
}

/* ---- the tests ------------------------------------------------------------------------------------------------ */

static void test_availability(void)
{
    expect(display_test_input_fits(false, true, 0) && display_test_input_fits(false, false, 1) && display_test_input_fits(false, true, 2),
           "available: a colour panel with touch or a key");
    expect(!display_test_input_fits(false, false, 0), "available: not with neither");
    expect(!display_test_input_fits(true, true, 1) && !display_test_input_fits(true, false, 0), "available: not on e-paper");
    expect(!display_test_available(false), "available: no input device registered, no row");
    pointer_present = true;
    expect(display_test_available(false) && !display_test_available(true), "available: a touch screen, not on e-paper");
    pointer_present = false;
    keypads_present = 1;
    expect(display_test_available(false), "available: a keypad alone");
    keypads_present = 0;
}

static void test_open_from_settings(void)
{
    int before = loads;
    expect(!display_test_event("sys.dtestx") && !display_test_event("sys.back") && !display_test_event(NULL),
           "verbs: another verb is not the test's");
    expect(display_test_event(DISPLAY_TEST_VERB) && loads == before, "open: the row's verb is taken, and nothing is built inside its tap");
    advance(10);
    expect(display_test_active() && overlay_up && loads == before + 1 && settings_hidden == 1,
           "open: the next pass puts the test on lumilang's overlay and hides the settings sheet");
    expect(shows("Align 1/6") && strip_up() && shows("\"emit\":\"" DISPLAY_TEST_VERB ".tap\""),
           "open: align first, the strip naming it, and a tap on the field reaches the test");
    expect(shows(DISPLAY_TEST_VERB ".previous\"") && shows(DISPLAY_TEST_VERB ".next\"") && shows(DISPLAY_TEST_VERB ".close\"")
           && !shows(DISPLAY_TEST_VERB ".settings\""), "open: previous, next and close, and no Settings without a hook");
    finish_test();
    expect(!display_test_active() && !overlay_up, "stop: the overlay is closed");
}

static void test_strip(void)
{
    display_test_start(DISPLAY_TEST_ALIGN);
    advance(10);
    int drawn = loads;
    advance(DISPLAY_TEST_STRIP_MS - 100);
    expect(strip_up() && loads == drawn, "strip: still there just before 4 s, nothing redrawn meanwhile");
    advance(200);
    expect(!strip_up() && loads == drawn + 1 && !shows("Align 1/6"), "strip: gone after 4 s, the picture alone");
    display_test_event(DISPLAY_TEST_VERB ".tap");
    advance(10);
    expect(strip_up() && loads == drawn + 2, "strip: a tap brings it back");
    display_test_event(DISPLAY_TEST_VERB ".tap");
    advance(10);
    expect(loads == drawn + 2, "strip: a tap while it is up only keeps it up");
    display_test_event(DISPLAY_TEST_VERB ".next");
    advance(10);
    expect(shows("Motion 2/6") && shows("g.uptime"), "strip: next shows motion, its bars on the uptime clock");
    display_test_event(DISPLAY_TEST_VERB ".next");
    advance(10);
    expect(shows("Colour 3/6") && shows("gradient-to") && !shows("burst0"), "strip: next again shows colour, with no other mode's classes");
    const char *const after_colour[] = {"Burst 4/6", "Ghost 5/6", "Light 6/6", "Align 1/6"};
    for (int step = 0; step < 4; step++) {
        display_test_event(DISPLAY_TEST_VERB ".next");
        advance(10);
        expect(shows(after_colour[step]), after_colour[step]);
    }
    display_test_event(DISPLAY_TEST_VERB ".previous");
    advance(10);
    expect(shows("Light 6/6"), "strip: previous goes from align back to light");
    display_test_event(DISPLAY_TEST_VERB ".close");
    expect(display_test_active(), "strip: close acts in the next pass, not inside its own tap");
    advance(10);
    expect(!display_test_active() && !overlay_up, "strip: close ends the test");
}

static void test_keys(void)
{
    expect(!display_test_key(KR_NEXT, true), "keys: not taken while no test runs");
    display_test_start(DISPLAY_TEST_ALIGN);
    advance(10);
    expect(display_test_key(KR_NEXT, true), "keys: next is taken");
    advance(10);
    expect(shows("Motion"), "keys: next from align shows motion");
    display_test_key(KR_DOWN, true);
    advance(10);
    expect(shows("Colour"), "keys: down is next too (colour)");
    display_test_key(KR_LEFT, true);
    advance(10);
    expect(shows("Motion"), "keys: left is previous (motion)");
    display_test_key(KR_ACT, true);
    advance(10);
    expect(display_test_active(), "keys: act does not leave where a key says back");
    display_test_key(KR_ACT, false);
    advance(10);
    expect(!display_test_active(), "keys: on a one-key board the hold (act) leaves");
    display_test_start(DISPLAY_TEST_COLOUR);
    display_test_key(KR_BACK, true);
    expect(!display_test_active(), "keys: back leaves");
    display_test_start(DISPLAY_TEST_COLOUR);
    display_test_key(KR_HOME, true);
    expect(!display_test_active(), "keys: home leaves");
}

static void test_awake_and_cap(void)
{
    wake_init(&wake, 1000, 2000, clock_ms);
    display_test_start(DISPLAY_TEST_MOTION);
    panel_present_t seen = PANEL_PRESENT_ACTIVE;
    for (int step = 0; step < 100; step++) {   /* 50 s of nobody touching */
        advance(500);
        seen = wake_tick(&wake, clock_ms);
    }
    expect(seen == PANEL_PRESENT_ACTIVE, "awake: 50 s without a touch, dim and off never fire under the test");
    finish_test();
    for (int step = 0; step < 6; step++) {
        advance(500);
        seen = wake_tick(&wake, clock_ms);
    }
    expect(seen == PANEL_PRESENT_OFF, "awake: and without the test the same panel goes off (the check can fail)");
    wake_init(&wake, 0, 0, clock_ms);
    display_test_start(DISPLAY_TEST_ALIGN);
    advance(DISPLAY_TEST_CAP_MS - 1000);
    expect(display_test_active(), "cap: still running a second before 10 minutes");
    advance(2000);
    expect(!display_test_active() && !overlay_up, "cap: ends after 10 minutes");
}

static void test_request(void)
{
    display_test_request(DISPLAY_TEST_COLOUR);
    advance(10);
    expect(display_test_active() && shows("Colour"), "request: another task can start a mode");
    display_test_request(DISPLAY_TEST_MODES);
    advance(10);
    expect(!display_test_active(), "request: and stop it");
}

static void hook(void)
{
    hook_calls++;
}

static void test_settings_seam(void)
{
    display_test_start(DISPLAY_TEST_ALIGN);
    double without = strip_centre();
    finish_test();
    display_test_set_settings_hook(hook);
    display_test_set_strip_inset(60);
    display_test_start(DISPLAY_TEST_ALIGN);
    display_test_event(DISPLAY_TEST_VERB ".settings");
    expect(hook_calls == 0, "seam: Settings acts in the next pass, not inside its own tap");
    advance(10);
    /* a 10 mm target at 160 dpi is 63 px; the strip 71 px tall, its centre at 480 - 60 - 71 + 35 = 384 px */
    expect(shows(DISPLAY_TEST_VERB ".settings\"") && hook_calls == 1, "seam: a Settings button only with a hook, and it calls it");
    expect(without > 92.49 && without < 92.51 && strip_centre() > 79.99 && strip_centre() < 80.01, "seam: the strip stands above the inset");
    finish_test();
    display_test_set_settings_hook(NULL);
    display_test_set_strip_inset(0);
}

static void test_refused(void)
{
    int hidden = settings_hidden;
    refuse_next = true;
    display_test_event(DISPLAY_TEST_VERB);
    advance(10);
    expect(!display_test_active() && !overlay_up && settings_hidden == hidden,
           "refused: a mode lumilang refuses is skipped, and the settings sheet stays where it was");
    display_test_event(DISPLAY_TEST_VERB);
    advance(10);
    expect(display_test_active() && settings_hidden == hidden + 1, "refused: with the pool free again it opens (the check can fail)");
    finish_test();
    refuse_next = true;
    expect(!display_test_start(DISPLAY_TEST_COLOUR) && !display_test_active(), "refused: start says so (the UI-119 seam reads it)");
    display_test_start(DISPLAY_TEST_ALIGN);
    refuse_next = true;
    advance(DISPLAY_TEST_STRIP_MS + 100);
    expect(!display_test_active(), "refused: a refused redraw (the strip leaving) ends the test rather than claim an overlay");
}

static void test_check_on_the_glass(void)
{
    checking = true;
    int drawn = loads;
    display_test_event(DISPLAY_TEST_VERB);
    advance(10);
    expect(!display_test_start(DISPLAY_TEST_ALIGN) && !display_test_active() && loads == drawn,
           "check: while a board-settings check is on the glass the test loads nothing over it");
    checking = false;
    expect(display_test_start(DISPLAY_TEST_ALIGN), "check: once it is over the test starts (the check can fail)");
    finish_test();
}

static void test_burst(void)
{
    display_test_start(DISPLAY_TEST_BURST);
    expect(shows("\"class\":\"{wrap(g.uptime, 66) < 33 ? 'burst0' : 'burst1'}\"") && shows("\"burst0\":{\"background-color\":\"#181818\"}")
           && shows("\"burst1\":{\"background-color\":\"#303030\"}") && shows("wrap(g.uptime * 540 / 1000"),
           "burst: the field changes tone every 33 ms between two dark greys, under motion's bars");
    int drawn = loads;
    advance(DISPLAY_TEST_STRIP_MS + 100);
    expect(loads == drawn + 1, "burst: lumilang times the tones; the panel reloads only to hide the strip");
    finish_test();
}

static void test_phases(void)
{
    display_test_start(DISPLAY_TEST_GHOST);
    advance(10);
    int drawn = loads;
    expect(shows("\"class\":\"white\",\"width\":240,\"height\":240,\"at\":[50.00,50.00]") && !shows("\"image\""),
           "ghost: first a white box of a quarter of the area, in the middle");
    advance(PHASE_TEST_MS - 20);
    expect(loads == drawn, "ghost: nothing reloads within the 4 s");
    advance(20);
    expect(loads == drawn + 1 && !strip_up() && !shows("\"class\":\"white\"") && !shows("\"image\""),
           "ghost: at 4 s one reload, black, and the strip gone in the same pass");
    advance(PHASE_TEST_MS);
    expect(shows("\"alt\":\"1 px checker\"") && shows("\"alt\":\"row pairs\"") && shows("\"tint\":\"#ffffff\""),
           "ghost: at 8 s a 1 px checker beside row pairs");
    char patterns[2][4096];
    const char *data = strstr(loaded, "\"data\":\"");
    snprintf(patterns[0], sizeof(patterns[0]), "%s", data ? data : "");
    advance(PHASE_TEST_MS);
    data = strstr(loaded, "\"data\":\"");
    snprintf(patterns[1], sizeof(patterns[1]), "%s", data ? data : "");
    expect(shows("\"alt\":\"1 px checker\"") && strcmp(patterns[0], patterns[1]),
           "ghost: at 12 s the same patches with other pixels: their inverse");
    advance(PHASE_TEST_MS);
    expect(shows("\"class\":\"white\",\"width\":240") && !shows("\"image\""), "ghost: at 16 s the box again");
    display_test_event(DISPLAY_TEST_VERB ".next");
    advance(10);
    expect(shows("Light 6/6") && shows("\"step15\":{\"background-color\":\"#ffffff\"}") && shows("\"step1\":{\"background-color\":\"#111111\"}"),
           "light: sixteen grey steps first, 17 levels apart");
    const char *const flats[] = {"#000000", "#ffffff", "#808080"};
    for (int phase = 0; phase < 3; phase++) {
        advance(PHASE_TEST_MS);
        char wanted[48];
        snprintf(wanted, sizeof(wanted), "\"flat\":{\"background-color\":\"%s\"}", flats[phase]);
        expect(shows(wanted) && !shows("\"step1\""), wanted);
    }
    advance(PHASE_TEST_MS);
    expect(shows("\"step15\""), "light: then the steps again");
    display_test_event(DISPLAY_TEST_VERB ".previous");
    advance(10);
    display_test_event(DISPLAY_TEST_VERB ".next");
    advance(10);
    expect(shows("\"step15\""), "light: entering it again starts at its first phase");
    advance(PHASE_TEST_MS);
    expect(shows("\"flat\""), "light: its phases step on from that entry");
    finish_test();
}

/* A round 1.28" glass at 188 dpi: TOUCH.md's 7 mm is 52 px, its 2 mm gap 15 px. */
static void test_round_strip(void)
{
    screen_width = screen_height = 240;
    screen_round = true;
    screen_dpi = 188;
    display_test_start(DISPLAY_TEST_ALIGN);
    expect(strip_up() && shows("\"min-width\":52,\"min-height\":52") && shows("\"gap\":15") && shows("\"width\":127,\"height\":60"),
           "round: two 7 mm controls 2 mm apart");
    expect(shows(DISPLAY_TEST_VERB ".next\"") && shows(DISPLAY_TEST_VERB ".close\"") && !shows(DISPLAY_TEST_VERB ".previous\""),
           "round: next and close, no previous");
    expect(strstr(loaded, "\"id\":\"display_test_mode\"") < strstr(loaded, "\"id\":\"display_test_strip\"") && shows("Align 1/6"),
           "round: the mode's name, above the controls");
    /* the inscribed square's bottom is 240 - (240 - 169) / 2 = 205; the strip's centre 205 - 60 + 30 = 175 px */
    expect(strip_centre() > 72.91 && strip_centre() < 72.93, "round: the strip stands on the inscribed square's bottom");
    finish_test();
    display_test_set_settings_hook(hook);
    display_test_start(DISPLAY_TEST_ALIGN);
    expect(shows(DISPLAY_TEST_VERB ".settings\"") && !shows(DISPLAY_TEST_VERB ".close\""), "round: Settings in place of close once hooked");
    finish_test();
    display_test_set_settings_hook(NULL);
    screen_width = screen_height = 480;
    screen_round = false;
    screen_dpi = 160;
}

static void test_large_screen(void)
{
    size_t longest = 0;
    screen_width = 1920;
    screen_height = 1080;
    display_test_set_settings_hook(hook);
    bool written = true;
    for (int mode = 0; mode < DISPLAY_TEST_MODES; mode++) {
        written = written && display_test_start((display_test_mode_t) mode) && strip_up() && shows("]}}");
        longest = strlen(loaded) > longest ? strlen(loaded) : longest;
    }
    display_test_start(DISPLAY_TEST_GHOST);
    advance(2 * PHASE_TEST_MS + 100);
    display_test_event(DISPLAY_TEST_VERB ".tap");
    advance(10);
    written = written && display_test_active() && strip_up() && shows("1 px checker") && shows("]}}");
    printf("      the longest document at 1920x1080: %zu bytes, ghost's patches %zu\n", longest, strlen(loaded));
    expect(written, "size: every mode with its strip and a Settings button is written whole at 1920x1080");
    finish_test();
    display_test_set_settings_hook(NULL);
    screen_width = screen_height = 480;
}

/* The strip stays only when asked; a phase is reached by the clock, and a phased mode's first picture only with its strip. */
static int print_document(char **argv, int argc)
{
    static const char *const NAMES[] = {"align", "motion", "colour", "burst", "ghost", "light"};
    int mode = 0, phase = 0;
    bool strip = false;
    while (mode < DISPLAY_TEST_MODES && strcmp(argv[2], NAMES[mode])) {
        mode++;
    }
    screen_width = atoi(argv[3]);
    screen_height = atoi(argv[4]);
    screen_round = !strcmp(argv[5], "round");
    for (int option = 6; option < argc; option++) {
        strip |= !strcmp(argv[option], "strip");
        sscanf(argv[option], "phase=%d", &phase);
        sscanf(argv[option], "dpi=%d", &screen_dpi);
    }
    bool phased = mode == DISPLAY_TEST_GHOST || mode == DISPLAY_TEST_LIGHT;
    if (mode == DISPLAY_TEST_MODES || (phased && !phase && !strip) || !display_test_start((display_test_mode_t) mode)) {
        return 2;   /* a phased mode's first picture leaves with its strip */
    }
    advance(10);
    advance(phase ? phase * PHASE_TEST_MS : strip ? 0 : DISPLAY_TEST_STRIP_MS);
    if (strip) {
        display_test_event(DISPLAY_TEST_VERB ".tap");
        advance(10);
    }
    printf("%s\n", loaded);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 6 && !strcmp(argv[1], "--document")) {
        return print_document(argv, argc);
    }
    if (argc == 4 && !strcmp(argv[1], "--letter")) {
        board_io_letter_rect_t letter[BOARD_IO_LETTER_RECTS];
        board_io_letter_rects(atoi(argv[2]), atoi(argv[3]), letter);
        for (int part = 0; part < BOARD_IO_LETTER_RECTS; part++) {
            printf("%d %d %d %d\n", letter[part].x, letter[part].y, letter[part].width, letter[part].height);
        }
        return 0;
    }
    test_availability();
    test_open_from_settings();
    test_strip();
    test_keys();
    test_awake_and_cap();
    test_request();
    test_settings_seam();
    test_refused();
    test_check_on_the_glass();
    test_burst();
    test_phases();
    test_round_strip();
    test_large_screen();
    printf("%s test_display_test: UI-118 behaviour, %d failure(s)\n", failures ? "FAIL" : "ok  ", failures);
    return failures != 0;
}
