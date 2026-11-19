/* The board-settings test's picture (confirm_pattern.c) as lumilang draws it on the records build: the target shown, a miss
 * patched in place, no press through to the screen beneath, and the e-paper code screen in black and white. @req HW-73
 * @req HW-106 */
#include <stdlib.h>
#include <string.h>

#include "lumilang_records_rig.h"
#include "lumilang_theme.h"

#include "builtin_doc.c"
#include "confirm_pattern.c"
#include "lumibundle.c"
#include "lumibundle_host.c"

#define INK 0x0000
#define PAPER 0xffff

static char got[160];

/* The rig's one pointer and no keys, as its input devices were. */
void panel_input_devices(bool *pointer, int *keypads)
{
    *pointer = true;
    *keypads = 0;
}

static int ink_count(int left, int top, int right, int bottom)
{
    int count = 0;
    for (int y = top; y <= bottom; y++) {
        for (int x = left; x <= right; x++) {
            count += rig_pixel(x, y) == INK;
        }
    }
    return count;
}

typedef struct {
    int x1, y1, x2, y2;
} box_t;

/* The overlay's record `id`'s box on the glass; false when it shows none. */
static bool box_of(const char *id, box_t *box)
{
    lumilang_dump_record_t row;
    if (!rig_record_in(rig_overlay(), id, &row)) {
        return false;
    }
    *box = (box_t) {row.area.x1, row.area.y1, row.area.x2, row.area.y2};
    return true;
}

/* The overlay's record `id`'s text as drawn; "(none)" when it shows none. */
static const char *text_of(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record_in(rig_overlay(), id, &row) && row.text ? row.text : "(none)";
}

/* The picture's state for `ask` and `view` loaded with its document (`load`) or patched over it; false when lumilang
 * refused it. */
static bool put(const confirm_geometry_t *geometry, const confirm_ask_t *ask, const confirm_view_t *view, bool paper, bool load)
{
    static const char *const LAYERS[] = {"sys_overlay"};   /* named once, as panel/main/main.c names its layers at start */
    static bool named;
    if (!named) named = lumilang_layers_name(LAYERS, 1) == LUMILANG_OK;
    char state[512];
    document_text_t text = {.text = state, .size = sizeof state};
    confirm_pattern_state(&text, geometry, ask, view, paper);
    lumilang_report_t report;
    char *doc = load ? builtin_doc("confirm") : NULL;
    bool done = text.used < text.size && (load ? doc && lumilang_overlay_load("confirm", doc, state, &report) == LUMILANG_OK :
                                                 lumilang_overlay_patch(state) == LUMILANG_OK);
    free(doc);
    rig_run(rig_now() + 20);
    return done;
}

static bool show(const confirm_geometry_t *geometry, const confirm_ask_t *ask, const confirm_view_t *view, bool paper)
{
    return put(geometry, ask, view, paper, true);
}

static bool patch(const confirm_geometry_t *geometry, const confirm_ask_t *ask, const confirm_view_t *view)
{
    return put(geometry, ask, view, false, false);
}

static confirm_geometry_t glass(int width, int height, int dpi, bool round)
{
    static const char *const layers[] = {"sys_overlay"};   /* kept by lumilang: main.c names the panel's layers once */
    static bool named;
    named = named || lumilang_layers_name(layers, 1) == LUMILANG_OK;
    rig_boot(width, height);
    lumilang_set_dpi(dpi);
    lumilang_set_shape(round ? "round" : "rect");
    lumilang_set_scale(1.0f);
    confirm_geometry_t geometry = {.width = width, .height = height, .dpi = dpi, .round = round};
    geometry.target = confirm_target_pixels(dpi, width, height);
    return geometry;
}

static void the_target_asked_for_shows_alone(void)
{
    confirm_geometry_t geometry = glass(480, 480, 170, false);
    confirm_ask_t ask = {.input = CONFIRM_TOUCH, .state = CONFIRM_ASKING, .digits = "47", .order = {2, 0, 3, 1}};
    confirm_view_t view = {.seconds = 30};
    bool shown = show(&geometry, &ask, &view, false);
    int far = 480 - geometry.target;
    snprintf(got, sizeof got, "shown %d, bottom-right border %04x, its dot %04x, top-left border %04x", shown,
             rig_pixel(far + 1, far + 1), rig_pixel(480 - geometry.target / 2, 480 - geometry.target / 2), rig_pixel(1, 1));
    expect("the bottom-right target alone shows, its dot in its middle", shown && rig_pixel(far + 1, far + 1) == INK &&
           rig_pixel(480 - geometry.target / 2, 480 - geometry.target / 2) == INK && rig_pixel(1, 1) == PAPER);
    ask.step = ask.aim = 1;
    patch(&geometry, &ask, &view);
    snprintf(got, sizeof got, "top-left border %04x, bottom-right border %04x", rig_pixel(1, 1), rig_pixel(far + 1, far + 1));
    expect("the next target replaces it once one is reached", rig_pixel(1, 1) == INK && rig_pixel(far + 1, far + 1) == PAPER);
    lumilang_overlay_close();
}

static void a_miss_is_marked_in_place(void)
{
    confirm_geometry_t geometry = glass(480, 480, 170, false);
    confirm_ask_t ask = {.input = CONFIRM_TOUCH, .state = CONFIRM_ASKING, .digits = "47", .order = {2, 0, 3, 1}, .misses = 1};
    confirm_view_t view = {.seconds = 30};
    show(&geometry, &ask, &view, false);
    int builds = lumilang_builds_debug();
    uint16_t before = rig_pixel(200, 150);
    view = (confirm_view_t) {.hint = CONFIRM_HINT_MISSED, .missed = true, .miss_x = 200, .miss_y = 150, .seconds = 29};
    bool patched = patch(&geometry, &ask, &view);
    snprintf(got, sizeof got, "patched %d, %04x -> %04x at the miss, hint '%s', builds %d -> %d", patched, before,
             rig_pixel(200, 150), text_of("confirm_hint"), builds, lumilang_builds_debug());
    expect("a miss draws its marker where it landed and says so, patched without a build",
           patched && before == PAPER && rig_pixel(200, 150) != PAPER && rig_pixel(200, 150) != INK &&
           !strncmp(text_of("confirm_hint"), "Missed: touch the square shown (1 of 3).", 40) && builds == lumilang_builds_debug());
    lumilang_overlay_close();
}

static int s_beneath;
static void count_beneath(const lumilang_event_t *event)
{
    s_beneath += event->kind == LUMILANG_EVENT_VERB && event->verb && !strcmp(event->verb, "beneath");
}

static void no_press_reaches_the_screen_beneath(void)
{
    static const char SCREEN[] = "{\"lumilang\":1,\"id\":\"under\",\"root\":{\"type\":\"box\",\"id\":\"under\",\"width\":\"100%\","
                                 "\"height\":\"100%\",\"on\":{\"tap\":{\"emit\":\"beneath\"}}}}";
    confirm_geometry_t geometry = glass(480, 480, 170, false);
    lumilang_report_t report;
    rig_load(SCREEN, NULL, &report);
    lumilang_on_event(count_beneath);
    s_beneath = 0;
    rig_tap(240, 400);
    int alone = s_beneath;
    confirm_ask_t ask = {.input = CONFIRM_TOUCH, .state = CONFIRM_ASKING, .digits = "47"};
    confirm_view_t view = {.seconds = 30};
    show(&geometry, &ask, &view, false);
    rig_tap(240, 400);
    rig_tap(30, 30);
    snprintf(got, sizeof got, "the screen's own tap reported %d time(s), with the picture up %d more", alone, s_beneath - alone);
    expect("with the picture up a tap reaches no widget beneath it (without, it does)", alone == 1 && s_beneath == 1);
    lumilang_on_event(NULL);
    lumilang_overlay_close();
}

enum { PAPER_WIDTH = 400, PAPER_HEIGHT = 300, MARK = 16 };   /* nm-epd-420; a third of the 10 mm target at 119 dpi */

static void paper_black_and_white(bool shown)
{
    int greys = 0;
    for (int y = 0; y < PAPER_HEIGHT; y++) {
        for (int x = 0; x < PAPER_WIDTH; x++) {
            greys += rig_pixel(x, y) != INK && rig_pixel(x, y) != PAPER;
        }
    }
    snprintf(got, sizeof got, "shown %d, %d pixels neither black nor white", shown, greys);
    expect("the code screen of a board without touch is black and white", shown && greys == 0);
    int right = PAPER_WIDTH - 1, bottom = PAPER_HEIGHT - 1;
    snprintf(got, sizeof got, "corners %04x %04x %04x %04x", rig_pixel(0, 0), rig_pixel(right, 0), rig_pixel(0, bottom),
             rig_pixel(right, bottom));
    expect("a mark in each of the four corners", rig_pixel(0, 0) == INK && rig_pixel(right, 0) == INK &&
           rig_pixel(0, bottom) == INK && rig_pixel(right, bottom) == INK);
    snprintf(got, sizeof got, "the countdown reads '%s'", text_of("confirm_count"));
    expect("it asks for patience, with no seconds counted", !strcmp(text_of("confirm_count"), "E-paper refreshes slowly: wait up to 15 s."));
}

static void paper_strip(void)
{
    box_t strip = {0};
    bool has_strip = box_of("confirm_strip", &strip);
    int cell = (strip.x2 - strip.x1 + 1) / 8, previous = 1 << 30, lighter = 0, first = 0;
    for (int step = 0; has_strip && step < 8; step++) {
        int dark = ink_count(strip.x1 + step * cell, strip.y1, strip.x1 + (step + 1) * cell - 1, strip.y2);
        lighter += dark < previous;
        first = step ? first : dark;
        previous = dark;
    }
    snprintf(got, sizeof got, "strip %d, %d of 8 steps lighter, the first %d of %d inked, the last %d", has_strip, lighter,
             first, cell * (strip.y2 - strip.y1 + 1), previous);
    expect("the strip has eight steps from solid black, each lighter than the last, the last white",
           has_strip && lighter == 8 && first == cell * (strip.y2 - strip.y1 + 1) && previous == 0);
}

static void paper_code(box_t *code)
{
    int rows = 0;
    bool has_code = box_of("confirm_code", code);
    for (int y = code->y1; has_code && y <= code->y2; y++) {
        rows += ink_count(code->x1, y, code->x2, y) > 0;
    }
    int middle = (code->x1 + code->x2) / 2;
    int left = ink_count(code->x1, code->y1, middle, code->y2), right = ink_count(middle + 1, code->y1, code->x2, code->y2);
    snprintf(got, sizeof got, "%d ink rows, %d and %d inked", rows, left, right);
    expect("the code is at least 40 pixel rows tall in one bit, both digits inked", rows >= 40 && left > 40 && right > 40);
}

static void paper_lines_clear(void)
{
    static const char *const LINES[] = {"confirm_hint", "confirm_code", "confirm_count", "confirm_strip"};
    int clear = 0, right = PAPER_WIDTH - MARK, bottom = PAPER_HEIGHT - MARK;
    for (size_t line = 0; line < sizeof LINES / sizeof LINES[0]; line++) {
        box_t area;
        clear += box_of(LINES[line], &area) && area.x1 >= 0 && area.x2 < PAPER_WIDTH && area.y1 >= 0 && area.y2 < PAPER_HEIGHT &&
                 (area.x1 >= MARK || area.y1 >= MARK) && (area.x2 < right || area.y1 >= MARK) &&
                 (area.x1 >= MARK || area.y2 < bottom) && (area.x2 < right || area.y2 < bottom);
    }
    snprintf(got, sizeof got, "%d of 4 lines clear", clear);
    expect("no line runs off the glass or over a corner mark", clear == 4);
}

/* The NM-EPD-420's code screen in its one-bit faces. */
static void the_paper_code_screen_is_black_and_white(void)
{
    setenv("LUMILANG_THEME_DISPLAY", "mono", 1);
    lumilang_theme_init();
    confirm_geometry_t geometry = glass(PAPER_WIDTH, PAPER_HEIGHT, 119, false);
    confirm_ask_t ask = {.input = CONFIRM_DIGITS, .state = CONFIRM_ASKING, .digits = "47"};
    confirm_view_t view = {.seconds = 0};
    paper_black_and_white(show(&geometry, &ask, &view, true));
    paper_strip();
    box_t code = {0};
    paper_code(&code);
    paper_lines_clear();
    static uint16_t first_code[PAPER_WIDTH];
    for (int x = 0; x < PAPER_WIDTH; x++) {
        first_code[x] = (uint16_t) ink_count(x, code.y1, x, code.y2);
    }
    memcpy(ask.digits, "74", 3);
    show(&geometry, &ask, &view, true);
    int changed = 0;
    for (int x = 0; x < PAPER_WIDTH; x++) {
        changed += first_code[x] != ink_count(x, code.y1, x, code.y2);
    }
    snprintf(got, sizeof got, "%d columns of the code changed", changed);
    expect("another code is another picture (the check can fail)", changed > 0);
    lumilang_overlay_close();
    unsetenv("LUMILANG_THEME_DISPLAY");
    lumilang_theme_init();
}

/* The same screen on other glass: every line inside it, inside the circle when round. */
static void every_line_fits_other_glass(void)
{
    static const confirm_geometry_t GLASS[] = {
        {.width = 240, .height = 240, .dpi = 167, .round = true}, {.width = 320, .height = 240, .dpi = 167},
        {.width = 480, .height = 480, .dpi = 160}, {.width = 800, .height = 480, .dpi = 217},
    };
    static const confirm_input_t INPUTS[] = {CONFIRM_DIGITS, CONFIRM_KEYS};
    static const char *const LINES[] = {"confirm_hint", "confirm_code", "confirm_count", "confirm_strip"};
    int inside = 0, lines = 0;
    for (size_t index = 0; index < sizeof GLASS / sizeof GLASS[0]; index++) {
        for (size_t input = 0; input < sizeof INPUTS / sizeof INPUTS[0]; input++) {
            confirm_geometry_t geometry = glass(GLASS[index].width, GLASS[index].height, GLASS[index].dpi, GLASS[index].round);
            confirm_ask_t ask = {.input = INPUTS[input], .state = CONFIRM_ASKING, .digits = "47"};
            confirm_view_t view = {.seconds = 30};
            show(&geometry, &ask, &view, false);
            for (size_t line = 0; line < sizeof LINES / sizeof LINES[0]; line++, lines++) {
                box_t box;
                bool found = box_of(LINES[line], &box);
                int centre_x = geometry.width / 2, centre_y = geometry.height / 2, radius = centre_x, corners_in = 1;
                for (int corner = 0; corner < 4; corner++) {
                    int x = corner & 1 ? box.x2 : box.x1, y = corner & 2 ? box.y2 : box.y1;
                    corners_in &= !geometry.round || (x - centre_x) * (x - centre_x) + (y - centre_y) * (y - centre_y) <= radius * radius;
                }
                inside += found && corners_in && box.x1 >= 0 && box.x2 < geometry.width && box.y1 >= 0 && box.y2 < geometry.height;
            }
            lumilang_overlay_close();
        }
    }
    snprintf(got, sizeof got, "%d of %d lines inside their glass", inside, lines);
    expect("on round, wide and large glass every line of the code screen is inside it", inside == lines);
}

/* The paper check first: lumilang_fonts_ready() fills the faces once, mono only when the theme says so then. */
RUN_ALL(the_paper_code_screen_is_black_and_white, the_target_asked_for_shows_alone, a_miss_is_marked_in_place,
        no_press_reaches_the_screen_beneath, every_line_fits_other_glass)
