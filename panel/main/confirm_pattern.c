/* @req HW-73 @req HW-106 */
#include "confirm_pattern.h"

#include <math.h>
#include <string.h>

#include "lumilang_debug.h"
#include "lumilang_fonts.h"
#include "lvgl.h"

#define STRIP_PIXELS 128   /* eight steps of 16 px */
#define STRIP_HEIGHT 8
#define STRIP_ROW_BYTES (STRIP_PIXELS / 8)
#define STRIP_BAYER_ROWS 4   /* the 4x4 Bayer pattern, tiled to STRIP_HEIGHT */

/* Eight steps from black to white, each a 4x4 Bayer dither of its own density: one bit per pixel, so a one-bit glass
 * shows it as drawn. An LVGL binary image's header and palette, then its four rows, which the image repeats. */
static const uint8_t STRIP_HEAD[] = {
    0x19, 0x07, 0x00, 0x00, STRIP_PIXELS, 0x00, STRIP_HEIGHT, 0x00, STRIP_ROW_BYTES, 0x00, 0x00, 0x00,   /* I1, 128 x 8 */
    0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff,   /* palette: 0 black, 1 white (bytes B G R A) */
};
static const uint8_t STRIP_ROWS[STRIP_BAYER_ROWS][STRIP_ROW_BYTES] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x11,0x11,0x55,0x55,0x55,0x55,0x77,0x77,0xff,0xff},
    {0x00,0x00,0x22,0x22,0xaa,0xaa,0xaa,0xaa,0xaa,0xaa,0xbb,0xbb,0xff,0xff,0xff,0xff},
    {0x00,0x00,0x00,0x00,0x44,0x44,0x55,0x55,0x55,0x55,0x55,0x55,0xdd,0xdd,0xff,0xff},
    {0x00,0x00,0x88,0x88,0xaa,0xaa,0xaa,0xaa,0xee,0xee,0xff,0xff,0xff,0xff,0xff,0xff},
};

static const char *const TITLE = "Keep this screen setup?", *const FOOTER = "If not, the last working setup comes back.";
static const char *const PATIENCE = "E-paper refreshes slowly: wait up to 15 s.";

/* A comma before every child but the first of a list. */
static void next_child(document_text_t *out, int *written)
{
    document_put(out, "%s", (*written)++ ? "," : "");
}

/* A box whose top-left corner is (x, y) on the glass, `style` its look, hidden while the expression `hidden` holds. */
static void plain(document_text_t *out, int *written, const confirm_geometry_t *geometry, int x, int y, int side,
                  const char *hidden, const char *style)
{
    next_child(out, written);
    document_put(out, "{\"type\":\"box\",");
    document_place(out, x, y, side, side, geometry->width, geometry->height);
    document_put(out, "%s%s%s,\"style\":{%s}}", hidden ? ",\"hidden\":\"" : "", hidden ? hidden : "", hidden ? "\"" : "", style);
}

/* A corner's target with its dot where to press, each shown while the state names that corner. */
static void build_targets(document_text_t *out, int *written, const confirm_geometry_t *geometry, bool paper)
{
    int dot = geometry->target / 3;
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        int x, y;
        confirm_corner_box(geometry, (confirm_corner_t) corner, &x, &y);
        char hidden[16], style[96];
        snprintf(hidden, sizeof(hidden), "{shown != %d}", corner);
        snprintf(style, sizeof(style), "\"border-color\":\"#000000\",\"border-width\":%d,\"border-radius\":%d",
                 geometry->target >= 40 ? 4 : 2, geometry->round ? geometry->target : 0);
        plain(out, written, geometry, x, y, geometry->target, hidden, style);
        int inset = (geometry->target - dot) / 2;
        plain(out, written, geometry, x + inset, y + inset, dot, hidden, "\"background-color\":\"#000000\"");
    }
    next_child(out, written);
    document_put(out, "{\"type\":\"box\",\"id\":\"confirm_miss\",\"width\":10,\"height\":10,\"at\":[\"{miss_x}\",\"{miss_y}\"],"
                 "\"hidden\":\"{!missed}\",\"style\":{\"background-color\":\"#%s\",\"border-radius\":5}}", paper ? "000000" : "c62828");
}

/* A solid mark in each corner: the glass reaches its corners, and a mirror or swap still shows in the code. */
static void build_marks(document_text_t *out, int *written, const confirm_geometry_t *geometry)
{
    char style[80];
    snprintf(style, sizeof(style), "\"background-color\":\"#000000\",\"border-radius\":%d", geometry->round ? geometry->target : 0);
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        int x, y;
        confirm_corner_box(geometry, (confirm_corner_t) corner, &x, &y);
        plain(out, written, geometry, x, y, geometry->target, NULL, style);
    }
}

/* The band the text may use: between the top and bottom targets, as wide as the glass is at the band's edge. */
static void text_band(const confirm_geometry_t *geometry, int *top, int *height, int *width)
{
    int x, below_top, above_bottom;
    confirm_corner_box(geometry, CONFIRM_TOP_LEFT, &x, &below_top);
    confirm_corner_box(geometry, CONFIRM_BOTTOM_LEFT, &x, &above_bottom);
    below_top += geometry->target;
    *top = below_top;
    *height = above_bottom - below_top;
    *width = geometry->width;
    if (geometry->round) {
        int radius = geometry->width / 2, reach = geometry->height / 2 - below_top;
        *width = 2 * (int) sqrtf((float) (radius * radius - reach * reach));
    }
    *width -= 8;
}

typedef struct {
    const lv_font_t *title, *ask, *count, *footer;   /* NULL: the line is left out */
    const lv_font_t *code;                           /* the code of a board without touch, as large as fits */
} confirm_fonts_t;

static int text_height(const char *text, const lv_font_t *font, int width)
{
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, 0, width, LV_TEXT_FLAG_NONE);
    return size.y;
}

/* The fullest set of lines that fits the band, richest first; `coded`: a small line follows the code. */
static confirm_fonts_t pick_fonts(const char *ask, int band, int width, bool coded)
{
    static const confirm_fonts_t CHOICES[] = {
        {&lumilang_title_22, &lumilang_body_17, &lumilang_numeral_44, &lumilang_body_17, &lumilang_display_62},
        {NULL, &lumilang_body_17, &lumilang_numeral_44, &lumilang_caption_12, &lumilang_display_62},
        {NULL, &lumilang_caption_12, &lumilang_numeral_44, NULL, &lumilang_numeral_44},
        {NULL, &lumilang_caption_12, &lumilang_title_22, NULL, &lumilang_title_22},
    };
    size_t last = sizeof(CHOICES) / sizeof(CHOICES[0]) - 1;
    for (size_t choice = 0; choice < last; choice++) {
        const confirm_fonts_t *candidate = &CHOICES[choice];
        int need = (candidate->title ? text_height(TITLE, candidate->title, width) : 0) +
                   text_height(ask, candidate->ask, width) +
                   (coded ? candidate->code->line_height + lumilang_caption_12.line_height : candidate->count->line_height) +
                   (candidate->footer ? text_height(FOOTER, candidate->footer, width) : 0);
        if (need <= band) {
            return *candidate;
        }
    }
    return CHOICES[last];
}

static bool has_keys(void)
{
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev; indev = lv_indev_get_next(indev)) {
        lv_indev_type_t type = lv_indev_get_type(indev);
        if (type == LV_INDEV_TYPE_KEYPAD || type == LV_INDEV_TYPE_ENCODER) {
            return true;
        }
    }
    return false;
}

/* What the test asks of the person, before a miss or the switch to digits says more. */
static const char *ask_line(const confirm_ask_t *ask)
{
    bool button = ask->later && has_keys() && !ask->fitting;   /* @req HW-144 */
    return ask->fitting ? "Press each square firmly as it appears." :
        ask->input == CONFIRM_TOUCH ? (button ? "Touch each square as it appears, or press any key." : "Touch each square as it appears.") :
        ask->input == CONFIRM_KEYS ? "Do you see this code? Type it on the setup page, or press any key." :
        "Do you see this code? Type it on the setup page.";
}

/* A centred black line in `font`, as wide as the band; `text` may read the state. */
static void label(document_text_t *out, int *written, const char *id, const lv_font_t *font, const char *text)
{
    next_child(out, written);
    document_put(out, "{\"type\":\"label\",\"id\":\"%s\",\"width\":\"fill\",\"max-lines\":16,\"text-align\":\"center\","
                 "\"style\":{\"font\":\"%s\",\"color\":\"#000000\"},\"text\":\"%s\"}", id, lumilang_font_role(font), text);
}

static void build_text(document_text_t *out, int *written, const confirm_geometry_t *geometry, const confirm_ask_t *ask)
{
    bool coded = ask->input != CONFIRM_TOUCH;
    int top, band, width;
    text_band(geometry, &top, &band, &width);
    if (coded) {
        band -= STRIP_HEIGHT + 6;
    }
    confirm_fonts_t fonts = pick_fonts(ask_line(ask), band, width, coded);
    next_child(out, written);
    document_put(out, "{\"type\":\"col\",");
    document_place(out, (geometry->width - width) / 2, top, width, band, geometry->width, geometry->height);
    document_put(out, ",\"gap\":0,\"justify\":\"center\",\"align\":\"center\",\"children\":[");
    int lines = 0;
    if (fonts.title) {
        label(out, &lines, "confirm_title", fonts.title, TITLE);
    }
    label(out, &lines, "confirm_hint", fonts.ask, "{hint}");
    if (coded) {
        label(out, &lines, "confirm_code", fonts.code, ask->digits);
    }
    label(out, &lines, "confirm_count", coded ? &lumilang_caption_12 : fonts.count, "{count}");
    if (fonts.footer) {
        label(out, &lines, "confirm_footer", fonts.footer, FOOTER);
    }
    document_put(out, "]}");
    if (coded) {
        int left = (geometry->width - STRIP_PIXELS) / 2;
        next_child(out, written);
        document_put(out, "{\"type\":\"box\",");
        document_place(out, left - 1, top + band + 2, STRIP_PIXELS + 2, STRIP_HEIGHT + 2, geometry->width, geometry->height);
        document_put(out, ",\"style\":{\"border-color\":\"#000000\",\"border-width\":1}}");
        next_child(out, written);
        document_put(out, "{\"type\":\"image\",\"id\":\"confirm_strip\",\"alt\":\"eight steps from black to white\",\"fit\":\"none\",");
        document_place(out, left, top + band + 3, STRIP_PIXELS, STRIP_HEIGHT, geometry->width, geometry->height);
        document_put(out, ",\"src\":{\"data\":\"");
        uint8_t image[sizeof(STRIP_HEAD) + STRIP_HEIGHT * STRIP_ROW_BYTES];
        memcpy(image, STRIP_HEAD, sizeof(STRIP_HEAD));
        for (int row = 0; row < STRIP_HEIGHT; row++) {
            memcpy(image + sizeof(STRIP_HEAD) + row * STRIP_ROW_BYTES, STRIP_ROWS[row % STRIP_BAYER_ROWS], STRIP_ROW_BYTES);
        }
        document_put_base64(out, image, sizeof(image));
        document_put(out, "\"}}");
    }
}

void confirm_pattern_document(document_text_t *out, const confirm_geometry_t *geometry, const confirm_ask_t *ask, bool paper)
{
    lumilang_fonts_ready();   /* the faces pick_fonts() measures are filled lazily, mono on e-paper */
    /* The root takes every press, so none reaches the screen beneath while the input device reports it. */
    document_put(out, "{\"lumilang\":1,\"id\":\"confirm\",\"root\":{\"type\":\"box\",\"id\":\"confirm\",\"width\":\"100%%\","
                 "\"height\":\"100%%\",\"style\":{\"background-color\":\"#ffffff\"},\"on\":{\"tap\":{\"set\":{\"pressed\":1}}},"
                 "\"children\":[");
    int written = 0;
    confirm_geometry_t layout = *geometry;
    if (ask->input == CONFIRM_TOUCH) {
        build_targets(out, &written, geometry, paper);
    } else {
        layout.target = geometry->target / 3 > 8 ? geometry->target / 3 : 8;
        build_marks(out, &written, &layout);
    }
    build_text(out, &written, &layout, ask);
    document_put(out, "]}}");
}

void confirm_pattern_state(document_text_t *out, const confirm_geometry_t *geometry, const confirm_ask_t *ask,
                           const confirm_view_t *view, bool paper)
{
    int shown = (int) confirm_ask_target(ask);   /* CONFIRM_CORNERS: none */
    int miss_x = document_hundredths(view->miss_x - 5, 10, geometry->width);
    int miss_y = document_hundredths(view->miss_y - 5, 10, geometry->height);
    document_put(out, "{\"shown\":%d,\"missed\":%d,\"miss_x\":%d.%02d,\"miss_y\":%d.%02d,\"hint\":\"", shown, view->missed,
                 miss_x / 100, miss_x % 100, miss_y / 100, miss_y % 100);
    if (view->hint == CONFIRM_HINT_MISSED) {
        document_put(out, "Missed: touch the square shown (%d of %d).", ask->misses, CONFIRM_MISSES);
    } else if (view->hint == CONFIRM_HINT_TYPE) {
        document_put(out, "Type %s on the setup page.", ask->digits);
    } else {
        document_put(out, "%s", ask_line(ask));
    }
    document_put(out, "\",\"count\":\"");
    if (paper) {
        document_put(out, "%s", PATIENCE);
    } else if (view->seconds >= 0) {
        document_put(out, "%d%s", view->seconds, ask->input == CONFIRM_TOUCH ? "" : " s");
    }
    document_put(out, "\"}");
}
