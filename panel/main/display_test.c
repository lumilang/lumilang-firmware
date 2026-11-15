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
#include "screen_confirm.h"

#define NO_REQUEST (-1)
#define TICK_SIZE 8
#define BAR_WIDTH 12            /* pixels */
#define GRID_STEP 32            /* pixels between grid lines */
#define REPEAT_MOST 16          /* lumilang/SPEC.md: a repeat counts 0 to 16 */
#define COLOUR_BAR_COUNT 8
#define RAMP_COUNT 4
#define RADIUS_MOST 512         /* the schema's border-radius ceiling */
#define TARGET_MILLIMETRES 10   /* lumilang/TOUCH.md's primary target, as the confirmation screen's */
#define ROUND_TARGET_MILLIMETRES 7   /* TOUCH.md's floor: two of them across a round glass's inscribed square */
#define GAP_MILLIMETRES 2       /* TOUCH.md 3, between two targets */
#define STRIP_PADDING 4         /* pixels */
#define DOCUMENT_BYTES 4096     /* transient, plus ghost's patches; the longest mode at 1920x1080 with strip and Settings writes 3,260 */
#define PHASE_MS 4000           /* ghost and light hold each picture this long */
#define BURST_MS 33             /* the render period every board shares (fps_overlay.c); no board states its glass's */
#define STEP_COUNT 16           /* light's grey steps */
#define PATCH_MILLIMETRES 8     /* ghost's 1 px patterns */
#define IMAGE_HEADER_BYTES 12   /* lumilang/SPEC.md: an inline image is an LVGL binary image, this header then its pixels */

static const char *TAG = "dtest";
static const char *const MODE_NAMES[DISPLAY_TEST_MODES] = {"Align", "Motion", "Colour", "Burst", "Ghost", "Light"};
static const int PHASE_COUNTS[DISPLAY_TEST_MODES] = {1, 1, 1, 1, 4, 4};
static const int BAR_SPEEDS[] = {60, 180, 540};   /* pixels a second */
static const char *const COLOUR_BARS[COLOUR_BAR_COUNT] = {"ffffff", "ffff00", "00ffff", "00ff00", "ff00ff", "ff0000", "0000ff", "000000"};
static const char *const RAMPS[RAMP_COUNT] = {"ff0000", "00ff00", "0000ff", "ffffff"};
static const char *const BURST_TONES[2] = {"181818", "303030"};   /* relative luminance 0.009 and 0.030: never a flash */
static const char *const LIGHT_FLATS[3] = {"000000", "ffffff", "808080"};

typedef enum { PATTERN_CHECKER, PATTERN_ROW_PAIRS } pattern_t;

static display_test_mode_t s_mode;
static volatile int s_request = NO_REQUEST;   /* written by any task, taken by service() */
static volatile bool s_poked;                 /* a tap or a key: show the strip */
static volatile bool s_settings_asked;        /* the strip's Settings: the hook runs outside the tap */
static bool s_up, s_fresh, s_strip_shown, s_phase_fresh;
static int s_phase;
static uint32_t s_started_at, s_strip_until, s_phase_at;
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
    int width, height, dpi;
    bool round;
} writer_t;

/* TOUCH.md 1: a length on the glass in whole pixels, rounded up with a twentieth of a pixel of tolerance. */
static int pixels_of(int millimetres, int dpi)
{
    double exact = millimetres * dpi / 25.4;
    int whole = (int) exact;
    return whole + (exact - whole > 0.05);
}

static int shorter_side(const writer_t *out)
{
    return out->width < out->height ? out->width : out->height;
}

static int patch_side(const writer_t *out)
{
    int side = pixels_of(PATCH_MILLIMETRES, out->dpi);
    return side < shorter_side(out) / 5 ? side : shorter_side(out) / 5;
}

static bool patches_shown(void)
{
    return s_mode == DISPLAY_TEST_GHOST && s_phase >= 2;
}

/* The base64 characters of one patch's image. */
static size_t patch_text_bytes(const writer_t *out)
{
    size_t side = (size_t) patch_side(out);
    return (IMAGE_HEADER_BYTES + side * side + 2) / 3 * 4;
}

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
            "\"at\":{\"%s\":\"{(i + %d) * %d * 100 / %d}\",\"%s\":50}}]},", lines, vertical ? "1" : "\"100%\"",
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
        put(out, "{\"type\":\"box\",\"class\":\"white\",\"width\":%d,\"height\":\"100%%\",\"at\":{\"x\":"
            "\"{(wrap(g.uptime * %d / 1000, %d) - %d) * 100 / %d}\",\"y\":50}},", BAR_WIDTH, BAR_SPEEDS[bar],
            out->width + BAR_WIDTH, BAR_WIDTH - BAR_WIDTH / 2, out->width);
    }
}

/* Motion over a field that changes tone every BURST_MS: the whole glass is redrawn each refresh, as a large update. */
static void burst_picture(writer_t *out, bool round)
{
    put(out, "{\"type\":\"box\",\"class\":\"{wrap(g.uptime, %d) < %d ? 'burst0' : 'burst1'}\","
        "\"width\":\"100%%\",\"height\":\"100%%\",\"at\":[50,50]},", 2 * BURST_MS, BURST_MS);
    motion_picture(out, round);
}

/* Byte `index` of a patch's A8 image: the header, then one alpha a pixel (255 shows the ink, 0 the black field). */
static uint8_t patch_byte(int side, pattern_t pattern, bool inverse, size_t index)
{
    if (index < IMAGE_HEADER_BYTES) {
        const uint8_t header[IMAGE_HEADER_BYTES] = {0x19, 14, 0, 0, (uint8_t) side, (uint8_t) (side >> 8),
                                                    (uint8_t) side, (uint8_t) (side >> 8), (uint8_t) side, (uint8_t) (side >> 8)};
        return header[index];   /* magic, format A8, no flags, width, height, stride */
    }
    size_t pixel = index - IMAGE_HEADER_BYTES;
    int x = (int) (pixel % (size_t) side), y = (int) (pixel / (size_t) side);
    bool lit = pattern == PATTERN_CHECKER ? (x + y) % 2 == 0 : y / 2 % 2 == 0;
    return lit != inverse ? 255 : 0;
}

/* One patch as an inline image, its pixels written as base64 straight into the document. */
static void patch(writer_t *out, pattern_t pattern, bool inverse, int left)
{
    static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int side = patch_side(out), top = (out->height - side) / 2;
    size_t bytes = IMAGE_HEADER_BYTES + (size_t) side * (size_t) side;
    put(out, "{\"type\":\"image\",\"class\":\"ink\",\"alt\":\"%s\",\"fit\":\"none\",\"width\":%d,\"height\":%d,\"at\":[%.2f,%.2f],"
        "\"src\":{\"data\":\"", pattern == PATTERN_CHECKER ? "1 px checker" : "row pairs", side, side,
        (left + side / 2) * 100.0 / out->width, (top + side / 2) * 100.0 / out->height);
    if (out->used + patch_text_bytes(out) >= out->size) {
        out->used = out->size;   /* show() sized the buffer for it: reaching here is a slip, and it refuses the document */
        return;
    }
    for (size_t first = 0; first < bytes; first += 3) {
        uint32_t group = 0;
        for (size_t offset = 0; offset < 3; offset++) {
            group = group << 8 | (first + offset < bytes ? patch_byte(side, pattern, inverse, first + offset) : 0);
        }
        for (int character = 0; character < 4; character++) {
            bool padding = first + (size_t) character > bytes;   /* 3 bytes make 4 characters; a missing byte is an '=' */
            out->text[out->used++] = padding ? '=' : ALPHABET[group >> (18 - 6 * character) & 63];
        }
    }
    put(out, "\"}},");
}

/* A white box of a quarter of the area, black, then the 1 px patterns and their inverse: retention shows as a remnant. */
static void ghost_picture(writer_t *out)
{
    if (s_phase == 0) {
        box(out, "white", out->width / 4, out->height / 4, out->width / 2, out->height / 2);
    }
}

/* The patches sit outside the `shapes` group, which draws no image; this writes their leading comma, not the caller,
 * so the document's own literals stay valid JSON for glyphcheck. */
static void ghost_patches(writer_t *out)
{
    int side = patch_side(out);
    put(out, ",");
    patch(out, PATTERN_CHECKER, s_phase == 3, out->width / 2 - side - side / 4);
    patch(out, PATTERN_ROW_PAIRS, s_phase == 3, out->width / 2 + side / 4);
    close_with(out, "");
}

/* Sixteen grey steps from black to white, then the whole glass black, white and half grey. */
static void light_picture(writer_t *out)
{
    if (s_phase > 0) {
        box(out, "flat", 0, 0, out->width, out->height);
        return;
    }
    for (int step = 0; step < STEP_COUNT; step++) {
        char class_name[8];
        snprintf(class_name, sizeof(class_name), "step%d", step);
        int left = step * out->width / STEP_COUNT, right = (step + 1) * out->width / STEP_COUNT;
        box(out, class_name, left, 0, right - left, out->height);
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

/* The classes every mode draws with, then only those of s_mode and its phase: a document carries no other mode's. */
static void classes(writer_t *out, int target, int radius)
{
    put(out, "\"classes\":{\"white\":{\"background-color\":\"#ffffff\"},\"grid\":{\"background-color\":\"#909090\"},"
        "\"frame\":{\"border-width\":1,\"border-color\":\"#ffffff\"},"
        "\"ring\":{\"border-width\":1,\"border-color\":\"#ffffff\",\"border-radius\":%d},"
        "\"strip\":{\"background-color\":\"#000000\",\"background-opacity\":80,\"color\":\"#ffffff\",\"padding\":4},"
        "\"key\":{\"background-color\":\"accent\",\"color\":\"on-accent\",\"min-width\":%d,\"min-height\":%d,\"padding\":%d,"
        "\"text-align\":\"center\"},", radius, target, target, target / 3);   /* a label has no vertical centring: the padding stands in */
    if (s_mode == DISPLAY_TEST_COLOUR) {
        for (int bar = 0; bar < COLOUR_BAR_COUNT; bar++) {
            put(out, "\"bar%d\":{\"background-color\":\"#%s\"},", bar, COLOUR_BARS[bar]);
        }
        for (int ramp = 0; ramp < RAMP_COUNT; ramp++) {
            put(out, "\"ramp%d\":{\"background-color\":\"#000000\",\"gradient-to\":\"#%s\",\"gradient-direction\":\"to-right\"},",
                ramp, RAMPS[ramp]);
        }
    } else if (s_mode == DISPLAY_TEST_BURST) {
        put(out, "\"burst0\":{\"background-color\":\"#%s\"},\"burst1\":{\"background-color\":\"#%s\"},", BURST_TONES[0],
            BURST_TONES[1]);
    } else if (s_mode == DISPLAY_TEST_GHOST) {
        put(out, "\"ink\":{\"tint\":\"#ffffff\"},");
    } else if (s_mode == DISPLAY_TEST_LIGHT && s_phase > 0) {
        put(out, "\"flat\":{\"background-color\":\"#%s\"},", LIGHT_FLATS[s_phase - 1]);
    } else if (s_mode == DISPLAY_TEST_LIGHT) {
        for (int step = 0; step < STEP_COUNT; step++) {
            int level = step * 255 / (STEP_COUNT - 1);
            put(out, "\"step%d\":{\"background-color\":\"#%02x%02x%02x\"},", step, level, level, level);
        }
    }
    close_with(out, "},");
}

static void strip_button(writer_t *out, const char *text, const char *verb)
{
    put(out, "{\"type\":\"label\",\"id\":\"display_test_%s\",\"class\":\"key\",\"text\":\"%s\",\"on\":{\"tap\":{\"emit\":\""
        DISPLAY_TEST_VERB ".%s\"}}},", verb, text, verb);
}

/* A control's side: 10 mm, or on a round glass the 7 mm floor; either no more than its space allows. */
static int target_side(const writer_t *out)
{
    if (!out->round) {
        int target = pixels_of(TARGET_MILLIMETRES, out->dpi);
        return target < shorter_side(out) / 4 ? target : shorter_side(out) / 4;
    }
    int target = pixels_of(ROUND_TARGET_MILLIMETRES, out->dpi);
    int room = (shorter_side(out) * 3 / 4 - pixels_of(GAP_MILLIMETRES, out->dpi) - 2 * STRIP_PADDING) / 2;
    return target < room ? target : room;
}

static void mode_label(writer_t *out, const char *placing)
{
    put(out, "{\"type\":\"label\",\"id\":\"display_test_mode\",%s\"text-align\":\"center\",\"text\":\"%s %d/%d\"},", placing,
        MODE_NAMES[s_mode], (int) s_mode + 1, (int) DISPLAY_TEST_MODES);
}

/* Along the bottom, above the inset: previous, the mode, next, close. A round glass has room for two controls inside its
 * inscribed square, so it drops previous (next wraps), puts the mode above them and Settings ("..."), once hooked, in
 * place of Close (back still leaves). */
static void strip(writer_t *out, int target)
{
    int width = out->width, height = out->height, strip_height = target + 2 * STRIP_PADDING;
    int gap = pixels_of(GAP_MILLIMETRES, out->dpi);
    int bottom = height - s_strip_inset - (out->round ? (shorter_side(out) - shorter_side(out) * 707 / 1000) / 2 : 0);
    double centre = (bottom - strip_height + strip_height / 2) * 100.0 / height;
    put(out, ",");
    if (out->round) {
        char placing[64];
        snprintf(placing, sizeof(placing), "\"class\":\"strip\",\"at\":[50,%.2f],", (bottom - strip_height - target / 3) * 100.0 / height);
        mode_label(out, placing);
    }
    put(out, "{\"type\":\"row\",\"id\":\"display_test_strip\",\"class\":\"strip\",\"width\":%d,\"height\":%d,\"at\":[50,%.2f],"
        "\"align\":\"center\",\"justify\":\"%s\",\"gap\":%d,\"children\":[", out->round ? 2 * target + gap + 2 * STRIP_PADDING : width,
        strip_height, centre, out->round ? "center" : "space-between", gap);
    if (out->round) {   /* one glyph each: a word and the label's padding would outgrow 7 mm */
        strip_button(out, ">", "next");
        strip_button(out, s_settings_hook ? "..." : "X", s_settings_hook ? "settings" : "close");
        close_with(out, "]}");
        return;
    }
    strip_button(out, "<", "previous");
    mode_label(out, "\"grow\":1,");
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
    int target = target_side(out), side = shorter_side(out);
    put(out, "{\"lumilang\":1,\"id\":\"display_test\",");
    classes(out, target, side / 2 < RADIUS_MOST ? side / 2 : RADIUS_MOST);
    put(out, "\"root\":{\"type\":\"box\",\"id\":\"display_test_field\",\"width\":\"100%%\",\"height\":\"100%%\","
        "\"style\":{\"background-color\":\"#000000\"},\"on\":{\"tap\":{\"emit\":\"" DISPLAY_TEST_VERB ".tap\"}},\"children\":["
        "{\"type\":\"shapes\",\"width\":\"100%%\",\"height\":\"100%%\",\"at\":[50,50],\"children\":[");
    switch (s_mode) {
    case DISPLAY_TEST_ALIGN: align_picture(out, out->round); break;
    case DISPLAY_TEST_MOTION: motion_picture(out, out->round); break;
    case DISPLAY_TEST_COLOUR: colour_picture(out); break;
    case DISPLAY_TEST_BURST: burst_picture(out, out->round); break;
    case DISPLAY_TEST_GHOST: ghost_picture(out); break;
    default: light_picture(out); break;
    }
    close_with(out, "]}");   /* the literals alone must stay valid JSON: glyphcheck reads them */
    if (patches_shown()) {
        ghost_patches(out);
    }
    if (s_strip_shown) {
        strip(out, target);
    }
    close_with(out, "]}}");
    return out->used < out->size;
}

/* s_mode as it should look now; false, with one log line, when it could not be written or lumilang refused it. */
static bool show(void)
{
    lumilang_screen_t screen = lumilang_screen();
    writer_t out = {.dpi = screen.dpi, .round = !strcmp(screen.shape, "round")};
    bool sized = lumilang_display_size(&out.width, &out.height);
    out.size = DOCUMENT_BYTES + (sized && patches_shown() ? 2 * patch_text_bytes(&out) : 0);
    out.text = sized ? malloc(out.size) : NULL;
    if (!out.text || !write_document(&out)) {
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
    if (panel_confirm_showing()) {
        ESP_LOGW(TAG, "%s skipped: a board-settings check is on the glass", MODE_NAMES[mode]);
        return false;
    }
    bool was_up = s_up;
    s_mode = mode;
    s_phase = 0;
    s_phase_fresh = true;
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
static void redraw(bool strip)
{
    s_strip_shown = strip;
    if (!show()) {
        display_test_stop();
    }
}

/* True when a phased mode moved on to its next picture just now. */
static bool phase_moved(uint32_t now_ms)
{
    bool moved = !s_phase_fresh && PHASE_COUNTS[s_mode] > 1 && now_ms - s_phase_at >= PHASE_MS;
    if (s_phase_fresh || moved) {
        s_phase_fresh = false;
        s_phase_at = now_ms;
        s_phase = moved ? (s_phase + 1) % PHASE_COUNTS[s_mode] : s_phase;
    }
    return moved;
}

/* A tap or key shows the strip for DISPLAY_TEST_STRIP_MS from now; after that it goes. */
static bool strip_wanted(uint32_t now_ms)
{
    if (s_poked) {
        s_poked = false;
        s_strip_until = now_ms + DISPLAY_TEST_STRIP_MS;
        return true;
    }
    return s_strip_shown && !((int32_t) (now_ms - s_strip_until) >= 0);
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
    bool moved = phase_moved(now_ms), strip = strip_wanted(now_ms);
    if (moved || strip != s_strip_shown) {
        redraw(strip);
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
