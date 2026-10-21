/* @req UI-118 @req UI-20 */
#include "display_test.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_letter.h"
#include "esp_log.h"
#include "lumilang.h"
#include "panel.h"

#define NO_REQUEST (-1)
#define TICK_SIZE 8
#define BAR_WIDTH 12            /* pixels */
#define GRID_STEP 32            /* pixels between grid lines */
#define REPEAT_MOST 16          /* lumilang/SPEC.md: a repeat counts 0 to 16 */
#define COLOUR_BAR_COUNT 8
#define RAMP_COUNT 4
#define RADIUS_MOST 512         /* the schema's border_radius ceiling */
#define TARGET_MILLIMETRES 10   /* lumilang/TOUCH.md's primary target, as the confirmation screen's */
#define DOCUMENT_BYTES 6144     /* transient; the longest mode at 1920x1080, strip and Settings shown, writes 3,727 */

static const char *TAG = "dtest";
static const char *const MODE_NAMES[DISPLAY_TEST_MODES] = {"Align", "Motion", "Colour"};
static const int BAR_SPEEDS[] = {60, 180, 540};   /* pixels a second */
static const char *const COLOUR_BARS[COLOUR_BAR_COUNT] = {"ffffff", "ffff00", "00ffff", "00ff00", "ff00ff", "ff0000", "0000ff", "000000"};
static const char *const RAMPS[RAMP_COUNT] = {"ff0000", "00ff00", "0000ff", "ffffff"};

static display_test_mode_t s_mode;
static volatile int s_request = NO_REQUEST;   /* written by any task, taken by service() */
static volatile bool s_poked;                 /* a tap or a key: show the strip */
static volatile bool s_settings_asked;        /* the strip's Settings: the hook runs outside the tap */
static bool s_up, s_fresh, s_strip_shown;
static uint32_t s_started_at, s_strip_until;
static int s_strip_inset;
static void (*s_settings_hook)(void);

bool display_test_input_fits(bool paper, bool pointer, int keypads)
{
    return !paper && (pointer || keypads > 0);
}

bool display_test_available(bool paper)
{
    bool pointer;
    int keypads;
    panel_input_devices(&pointer, &keypads);
    return display_test_input_fits(paper, pointer, keypads);
}

bool display_test_active(void)
{
    return s_up;
}

void display_test_set_strip_inset(int bottom_pixels)
{
    s_strip_inset = bottom_pixels;
}

void display_test_set_settings_hook(void (*hook)(void))
{
    s_settings_hook = hook;
}

void display_test_request(display_test_mode_t mode)
{
    s_request = (int) mode;
}

/* ---- the document --------------------------------------------------------------------------------------------- */

typedef struct {
    char *text;
    size_t size, used;
    int width, height;
} writer_t;

static void put(writer_t *out, const char *format, ...)
{
    if (out->used >= out->size) {
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    int wrote = vsnprintf(out->text + out->used, out->size - out->used, format, arguments);
    va_end(arguments);
    out->used = wrote < 0 ? out->size : out->used + (size_t) wrote;
}

/* Closes a list or an object, dropping the comma its last item left. */
static void close_with(writer_t *out, const char *closer)
{
    if (out->used > 0 && out->used < out->size && out->text[out->used - 1] == ',') {
        out->used--;
    }
    put(out, "%s", closer);
}

/* A box of the picture at whole pixels: lumilang puts a box's left edge at its rounded centre less half its width. */
static void box(writer_t *out, const char *class_name, int x, int y, int width, int height)
{
    put(out, "{\"type\":\"box\",\"class\":\"%s\",\"width\":%d,\"height\":%d,\"at\":[%.2f,%.2f]},", class_name, width, height,
        (x + width / 2) * 100.0 / out->width, (y + height / 2) * 100.0 / out->height);
}

/* One 1 px line every GRID_STEP pixels across `extent`, in repeats of at most REPEAT_MOST. */
static void grid_lines(writer_t *out, bool vertical, int extent)
{
    int count = (extent - 1) / GRID_STEP + 1;
    for (int first = 0; first < count; first += REPEAT_MOST) {
        int lines = count - first < REPEAT_MOST ? count - first : REPEAT_MOST;
        put(out, "{\"type\":\"repeat\",\"count\":%d,\"children\":[{\"type\":\"box\",\"class\":\"grid\",\"width\":%s,\"height\":%s,"
            "\"at\":{\"%s\":{\"expr\":\"(i + %d) * %d * 100 / %d\"},\"%s\":50}}]},", lines, vertical ? "1" : "\"100%\"",
            vertical ? "\"100%\"" : "1", vertical ? "x" : "y", first, GRID_STEP, extent, vertical ? "y" : "x");
    }
}

/* The frame, a tick at each corner (a round glass has none there: at the middle of each edge) and a circle on a round one. */
static void marks(writer_t *out, bool round)
{
    int width = out->width, height = out->height;
    put(out, "{\"type\":\"box\",\"class\":\"frame\",\"width\":\"100%%\",\"height\":\"100%%\",\"at\":[50,50]},");
    int far_x = width - TICK_SIZE, far_y = height - TICK_SIZE;
    int mid_x = (width - TICK_SIZE) / 2, mid_y = (height - TICK_SIZE) / 2;
    const int tick_x[2][4] = {{0, far_x, far_x, 0}, {mid_x, far_x, mid_x, 0}};
    const int tick_y[2][4] = {{0, 0, far_y, far_y}, {0, mid_y, far_y, mid_y}};
    for (int tick = 0; tick < 4; tick++) {
        box(out, "white", tick_x[round][tick], tick_y[round][tick], TICK_SIZE, TICK_SIZE);
    }
    if (round) {
        int side = width < height ? width : height;
        box(out, "ring", (width - side) / 2, (height - side) / 2, side, side);
    }
}

static void align_picture(writer_t *out, bool round)
{
    grid_lines(out, true, out->width);
    grid_lines(out, false, out->height);
    marks(out, round);
    board_io_letter_rect_t letter[BOARD_IO_LETTER_RECTS];
    board_io_letter_rects(out->width, out->height, letter);
    for (int part = 0; part < BOARD_IO_LETTER_RECTS; part++) {
        box(out, "white", letter[part].x, letter[part].y, letter[part].width, letter[part].height);
    }
}

/* A bar's left edge is (uptime x speed) mod (width + its own) less its own width: it enters on the left and repeats. */
static void motion_picture(writer_t *out, bool round)
{
    marks(out, round);
    for (size_t bar = 0; bar < sizeof(BAR_SPEEDS) / sizeof(BAR_SPEEDS[0]); bar++) {
        put(out, "{\"type\":\"box\",\"class\":\"white\",\"width\":%d,\"height\":\"100%%\",\"at\":{\"x\":{\"expr\":"
            "\"(wrap(g.uptime * %d / 1000, %d) - %d) * 100 / %d\"},\"y\":50}},", BAR_WIDTH, BAR_SPEEDS[bar],
            out->width + BAR_WIDTH, BAR_WIDTH - BAR_WIDTH / 2, out->width);
    }
}

/* Eight bars over four ramps from black: the bars in the order a wrong colour order or inversion shows at a glance. */
static void colour_picture(writer_t *out)
{
    int width = out->width, bars_height = out->height * 6 / 10, ramp_height = out->height / 10;
    for (int bar = 0; bar < COLOUR_BAR_COUNT; bar++) {
        char class_name[8];
        snprintf(class_name, sizeof(class_name), "bar%d", bar);
        int left = bar * width / COLOUR_BAR_COUNT, right = (bar + 1) * width / COLOUR_BAR_COUNT;
        box(out, class_name, left, 0, right - left, bars_height);
    }
    for (int ramp = 0; ramp < RAMP_COUNT; ramp++) {
        char class_name[8];
        snprintf(class_name, sizeof(class_name), "ramp%d", ramp);
        box(out, class_name, 0, bars_height + ramp * ramp_height, width, ramp_height);
    }
}

static void classes(writer_t *out, int target, int radius)
{
    put(out, "\"classes\":{\"white\":{\"background_color\":\"#ffffff\"},\"grid\":{\"background_color\":\"#909090\"},"
        "\"frame\":{\"border_width\":1,\"border_color\":\"#ffffff\"},"
        "\"ring\":{\"border_width\":1,\"border_color\":\"#ffffff\",\"border_radius\":%d},"
        "\"strip\":{\"background_color\":\"#000000\",\"background_opacity\":80,\"color\":\"#ffffff\",\"padding\":4},"
        "\"key\":{\"background_color\":\"accent\",\"color\":\"on_accent\",\"min_width\":%d,\"min_height\":%d,\"padding\":%d,"
        "\"text_align\":\"center\"},", radius, target, target, target / 3);   /* a label has no vertical centring: the padding stands in */
    for (int bar = 0; bar < COLOUR_BAR_COUNT; bar++) {
        put(out, "\"bar%d\":{\"background_color\":\"#%s\"},", bar, COLOUR_BARS[bar]);
    }
    for (int ramp = 0; ramp < RAMP_COUNT; ramp++) {
        put(out, "\"ramp%d\":{\"background_color\":\"#000000\",\"gradient_to\":\"#%s\",\"gradient_direction\":\"to_right\"},",
            ramp, RAMPS[ramp]);
    }
    close_with(out, "},");
}

static void strip_button(writer_t *out, const char *text, const char *verb)
{
    put(out, "{\"type\":\"label\",\"id\":\"display_test_%s\",\"class\":\"key\",\"text\":\"%s\",\"on\":{\"tap\":{\"emit\":\""
        DISPLAY_TEST_VERB ".%s\"}}},", verb, text, verb);
}

/* Along the bottom, above the inset (and on a round glass narrower and raised off the curve): previous, the mode, next. */
static void strip(writer_t *out, bool round, int target)
{
    int width = out->width, height = out->height, strip_height = target + 8;
    int bottom = height - s_strip_inset - (round ? height / 10 : 0);
    put(out, ",{\"type\":\"row\",\"id\":\"display_test_strip\",\"class\":\"strip\",\"width\":%d,\"height\":%d,\"at\":[50,%.2f],"
        "\"align\":\"center\",\"justify\":\"space_between\",\"gap\":\"2mm\",\"children\":[", round ? width * 6 / 10 : width, strip_height,
        (bottom - strip_height + strip_height / 2) * 100.0 / height);
    strip_button(out, "<", "previous");
    put(out, "{\"type\":\"label\",\"grow\":1,\"text_align\":\"center\",\"text\":\"%s %d/%d\"},", MODE_NAMES[s_mode],
        (int) s_mode + 1, (int) DISPLAY_TEST_MODES);
    strip_button(out, ">", "next");
    if (s_settings_hook) {
        strip_button(out, "Settings", "settings");
    }
    strip_button(out, "Close", "close");
    close_with(out, "]}");
}

/* The whole screen for s_mode: a field whose tap shows the strip, the picture as one `shapes` group, the strip if shown. */
static bool write_document(writer_t *out)
{
    lumilang_screen_t screen = lumilang_screen();
    bool round = !strcmp(screen.shape, "round");
    int side = out->width < out->height ? out->width : out->height;
    int target = (TARGET_MILLIMETRES * screen.dpi * 10 + 253) / 254;
    target = target < side / 4 ? target : side / 4;
    put(out, "{\"lumilang\":1,\"id\":\"display_test\",");
    classes(out, target, side / 2 < RADIUS_MOST ? side / 2 : RADIUS_MOST);
    put(out, "\"root\":{\"type\":\"box\",\"id\":\"display_test_field\",\"width\":\"100%%\",\"height\":\"100%%\","
        "\"style\":{\"background_color\":\"#000000\"},\"on\":{\"tap\":{\"emit\":\"" DISPLAY_TEST_VERB ".tap\"}},\"children\":["
        "{\"type\":\"shapes\",\"width\":\"100%%\",\"height\":\"100%%\",\"at\":[50,50],\"children\":[");
    if (s_mode == DISPLAY_TEST_ALIGN) {
        align_picture(out, round);
    } else if (s_mode == DISPLAY_TEST_MOTION) {
        motion_picture(out, round);
    } else {
        colour_picture(out);
    }
    close_with(out, "]}");   /* the literals alone must stay valid JSON: glyphcheck reads them */
    if (s_strip_shown) {
        strip(out, round, target);
    }
    close_with(out, "]}}");
    return out->used < out->size;
}

/* s_mode as it should look now; false, with one log line, when it could not be written or lumilang refused it. */
static bool show(void)
{
    writer_t out = {.text = malloc(DOCUMENT_BYTES), .size = DOCUMENT_BYTES};
    if (!out.text || !lumilang_display_size(&out.width, &out.height) || !write_document(&out)) {
        ESP_LOGW(TAG, "%s skipped: its document could not be written", MODE_NAMES[s_mode]);
        free(out.text);
        return false;
    }
    lumilang_report_t report;
    lumilang_err_t result = lumilang_overlay_load("display_test", out.text, NULL, &report);
    free(out.text);
    if (result != LUMILANG_OK) {
        ESP_LOGW(TAG, "%s skipped: lumilang refused it (%s)", MODE_NAMES[s_mode], lumilang_err_name(result));
    }
    return result == LUMILANG_OK;
}

/* ---- running -------------------------------------------------------------------------------------------------- */

static display_test_mode_t mode_after(display_test_mode_t mode, int step)
{
    return (display_test_mode_t) ((mode + DISPLAY_TEST_MODES + step) % DISPLAY_TEST_MODES);
}

void display_test_stop(void)
{
    if (s_up) {
        lumilang_overlay_close();
    }
    s_up = s_poked = s_strip_shown = false;
}

bool display_test_start(display_test_mode_t mode)
{
    if (mode >= DISPLAY_TEST_MODES) {
        return false;
    }
    bool was_up = s_up;
    s_mode = mode;
    s_strip_shown = true;   /* the strip names the mode for the first seconds */
    if (!show()) {
        s_up = s_strip_shown = false;   /* a refused load leaves no overlay up */
        return false;
    }
    if (!was_up) {
        s_fresh = true;
        ui_settings_hide();
    }
    s_up = true;
    s_poked = true;
    return true;
}

bool display_test_event(const char *verb)
{
    size_t length = strlen(DISPLAY_TEST_VERB);
    if (!verb || strncmp(verb, DISPLAY_TEST_VERB, length) || (verb[length] && verb[length] != '.')) {
        return false;
    }
    const char *action = verb[length] ? verb + length + 1 : "";
    s_poked = true;
    if (!*action) {
        display_test_request(DISPLAY_TEST_ALIGN);
    } else if (!strcmp(action, "previous")) {
        display_test_request(mode_after(s_mode, -1));
    } else if (!strcmp(action, "next")) {
        display_test_request(mode_after(s_mode, 1));
    } else if (!strcmp(action, "close")) {
        display_test_request(DISPLAY_TEST_MODES);
    } else if (!strcmp(action, "settings")) {
        s_settings_asked = true;
    }
    return true;
}

/* A refused redraw leaves no overlay up, so it ends the test. */
static void strip_shown(bool shown)
{
    s_strip_shown = shown;
    if (!show()) {
        display_test_stop();
    }
}

void display_test_service(wake_t *wake, uint32_t now_ms)
{
    int asked = s_request;
    if (asked != NO_REQUEST) {
        s_request = NO_REQUEST;
        if (asked == DISPLAY_TEST_MODES) {
            display_test_stop();
        } else {
            display_test_start((display_test_mode_t) asked);
        }
    }
    if (!s_up) {
        return;
    }
    if (s_settings_asked) {
        s_settings_asked = false;
        if (s_settings_hook) {
            s_settings_hook();
        }
    }
    if (s_fresh) {
        s_fresh = false;
        s_started_at = now_ms;
    }
    wake->seen_ms = now_ms;   /* dim and off never fire under the test */
    if (s_poked) {
        s_poked = false;
        s_strip_until = now_ms + DISPLAY_TEST_STRIP_MS;
        if (!s_strip_shown) {
            strip_shown(true);
        }
    } else if (s_strip_shown && (int32_t) (now_ms - s_strip_until) >= 0) {
        strip_shown(false);
    }
    if (s_up && now_ms - s_started_at >= DISPLAY_TEST_CAP_MS) {
        display_test_stop();
    }
}

bool display_test_key(ks_role_t role, bool can_back)
{
    if (!s_up) {
        return false;
    }
    s_poked = true;
    switch (role) {
    case KR_NEXT: case KR_DOWN: case KR_RIGHT: case KR_JUMP_NEXT:
        display_test_request(mode_after(s_mode, 1));
        break;
    case KR_PREV: case KR_UP: case KR_LEFT: case KR_JUMP_PREV:
        display_test_request(mode_after(s_mode, -1));
        break;
    case KR_BACK: case KR_HOME:
        display_test_stop();
        break;
    case KR_ACT:   /* a one-key board's hold */
        if (!can_back) {
            display_test_stop();
        }
        break;
    default:
        break;
    }
    return true;
}
