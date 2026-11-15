/* @req HW-73 @req HW-106 */
#include "confirm_pattern.h"

#include <math.h>
#include <string.h>

#include "lumilang_fonts.h"
#include "lvgl.h"

#define STRIP_HEIGHT 8   /* the strip's 128 x 8 picture below the text, in a 1 px frame */
#define TITLE_TEXT "Keep this screen setup?"   /* measured here, drawn by screens/confirm.lumi.json (test_builtin_docs) */
#define FOOTER_TEXT "If not, the last working setup comes back."

/* screens/confirm.lumi.json repeats its corners in confirm_corner_t's order; its classes r1..r6 are these rungs. */
/* Rungs of the font ladder plus one (1 caption .. 6 display), 0 leaving the line out. */
enum { RUNG_CAPTION = 1, RUNG_LABEL, RUNG_BODY, RUNG_TITLE, RUNG_NUMERAL, RUNG_DISPLAY };
/* The lines top to bottom; the code shows on a board without touch, and its countdown below it in caption. */
enum { LINE_TITLE, LINE_ASK, LINE_CODE, LINE_COUNT, LINE_FOOTER, LINES };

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

/* Pixels `text` takes in rung `rung`'s face wrapped to `width`; none for a line left out. */
static int text_height(const char *text, int rung, int width)
{
    lv_point_t size = {0};
    if (rung && text) {
        lv_text_get_size(&size, text, lumilang_font_rung(rung - 1), 0, 0, width, LV_TEXT_FLAG_NONE);
    }
    return size.y;
}

/* The fullest set of lines that fits the band, richest first, into `rungs`; the last is taken unmeasured. */
static void pick_fonts(unsigned char rungs[LINES], const char *ask, int band, int width, bool coded)
{
    static const unsigned char CHOICES[][LINES] = {
        {RUNG_TITLE, RUNG_BODY, RUNG_DISPLAY, RUNG_NUMERAL, RUNG_BODY},
        {0, RUNG_BODY, RUNG_DISPLAY, RUNG_NUMERAL, RUNG_CAPTION},
        {0, RUNG_CAPTION, RUNG_NUMERAL, RUNG_NUMERAL, 0},
        {0, RUNG_CAPTION, RUNG_TITLE, RUNG_TITLE, 0},
    };
    const char *texts[LINES] = {TITLE_TEXT, ask, coded ? "0" : NULL, "0", FOOTER_TEXT};
    size_t last = sizeof(CHOICES) / sizeof(CHOICES[0]) - 1;
    for (size_t choice = 0;; choice++) {
        memcpy(rungs, CHOICES[choice], LINES);
        rungs[LINE_COUNT] = coded ? RUNG_CAPTION : rungs[LINE_COUNT];
        int need = 0;
        for (int line = 0; choice < last && line < LINES; line++) {
            need += text_height(texts[line], rungs[line], width);
        }
        if (choice == last || need <= band) {
            return;
        }
    }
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

/* What the test asks of the person on `input`, before a miss or the switch to digits says more. */
static const char *ask_line(const confirm_ask_t *ask, confirm_input_t input)
{
    bool button = ask->later && has_keys() && !ask->fitting;   /* @req HW-144 */
    return ask->fitting ? "Press each square firmly as it appears." :
        input == CONFIRM_TOUCH ? (button ? "Touch each square as it appears, or press any key." : "Touch each square as it appears.") :
        input == CONFIRM_KEYS ? "Do you see this code? Type it on the setup page, or press any key." :
        "Do you see this code? Type it on the setup page.";
}

void confirm_pattern_state(document_text_t *out, const confirm_geometry_t *geometry, const confirm_ask_t *ask,
                           const confirm_view_t *view, bool paper)
{
    confirm_input_t input = view->hint == CONFIRM_HINT_TYPE ? CONFIRM_TOUCH : ask->input;   /* laid out before the switch */
    bool coded = input != CONFIRM_TOUCH;
    confirm_geometry_t layout = *geometry;
    if (coded) {
        layout.target = geometry->target / 3 > 8 ? geometry->target / 3 : 8;
    }
    int side = layout.target, left, top, right, bottom, band_top, band, width;
    confirm_corner_box(&layout, CONFIRM_TOP_LEFT, &left, &top);
    confirm_corner_box(&layout, CONFIRM_BOTTOM_RIGHT, &right, &bottom);
    text_band(&layout, &band_top, &band, &width);
    band -= coded ? STRIP_HEIGHT + 6 : 0;
    const char *asked = ask_line(ask, input);
    unsigned char rungs[LINES];
    pick_fonts(rungs, asked, band, width, coded);
    document_put(out, "{\"side\":%d,\"round\":%d,\"paper\":%d,\"coded\":%d,\"ask\":\"%s\",\"digits\":\"%s\","
                 "\"title\":%d,\"ask_font\":%d,\"code\":%d,\"count\":%d,\"footer\":%d,\"band_w\":%d,\"band_h\":%d,"
                 "\"shown\":%d,\"missed\":%d,\"hint\":%d,\"misses\":%d,\"seconds\":%d",
                 side, layout.round, paper, coded, asked, ask->digits, rungs[LINE_TITLE], rungs[LINE_ASK], rungs[LINE_CODE],
                 rungs[LINE_COUNT], rungs[LINE_FOOTER], width, band, (int) confirm_ask_target(ask), view->missed,
                 (int) view->hint, ask->misses, view->seconds);
    /* Each `at` as the document names it, its first pixel and size; x keys on the width, y keys on the height. */
    static const char AT_KEYS[][8] = {"left", "top", "right", "bottom", "miss_x", "miss_y", "band_y", "strip_y"};
    int first[] = {left, top, right, bottom, view->miss_x - 5, view->miss_y - 5, band_top, band_top + band + 2};
    int size[] = {side, side, side, side, 10, 10, band, STRIP_HEIGHT + 2};
    for (int key = 0; key < (int) (sizeof first / sizeof first[0]); key++) {
        int hundredths = document_hundredths(first[key], size[key], key % 2 || key >= 6 ? layout.height : layout.width);
        document_put(out, ",\"%s\":%d.%02d", AT_KEYS[key], hundredths / 100, hundredths % 100);
    }
    document_put(out, "}");
}
