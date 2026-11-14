/* @req HW-73 @req HW-106 */
#include "confirm_pattern.h"

#include <math.h>

#include "lumilang_fonts.h"
#include "lvgl.h"

#define STRIP_HEIGHT 8   /* the strip's 128 x 8 picture below the text, in a 1 px frame */
#define TITLE_TEXT "Keep this screen setup?"   /* measured here, drawn by the document */
#define FOOTER_TEXT "If not, the last working setup comes back."
#define STRINGIFY(value) #value
#define TEXT_OF(value) STRINGIFY(value)

/* The corners are a repeat in the order of confirm_corner_t. The strip is eight steps from black to white, each a 4x4
 * Bayer dither of its own density, as an LVGL one-bit image: a one-bit glass shows it as drawn. Classes r1..r6 are the
 * font roles caption..display (r2, label, unused), so a state names a line's face by its rung plus one. */
const char CONFIRM_PATTERN_DOCUMENT[] =
    "{\"lumilang\":1,\"id\":\"confirm\",\"classes\":{\"c\":{\"border-color\":\"#000000\",\"border-width\":2,"
    "\"justify\":\"center\",\"align\":\"center\"},\"thick\":{\"border-width\":4},\"mark\":{\"background-color\":\"#000000\","
    "\"border-width\":0},\"round\":{\"border-radius\":32767},\"ink\":{\"background-color\":\"#000000\"},"
    "\"red\":{\"background-color\":\"#c62828\"},\"l\":{\"width\":\"fill\",\"text-align\":\"center\","
    "\"color\":\"#000000\"},\"r1\":{\"font\":\"caption\"},\"r3\":{\"font\":\"body\"},"
    "\"r4\":{\"font\":\"title\"},\"r5\":{\"font\":\"numeral\"},\"r6\":{\"font\":\"display\"}},"
    "\"root\":{\"type\":\"box\",\"id\":\"confirm\",\"width\":\"100%\",\"height\":\"100%\",\"style\":{\"background-color\":"
    "\"#ffffff\"},\"on\":{\"tap\":{\"set\":{\"pressed\":1}}},\"children\":["
    "{\"type\":\"repeat\",\"count\":4,\"children\":[{\"type\":\"col\",\"width\":\"{side}\",\"height\":\"{side}\","
    "\"at\":[\"{i % 3 ? right : left}\",\"{i < 2 ? top : bottom}\"],\"hidden\":\"{!coded && shown != i}\","
    "\"class\":[\"c\",\"{coded ? 'mark' : side >= 40 ? 'thick' : ''}\",\"{round ? 'round' : ''}\"],\"children\":["
    "{\"type\":\"box\",\"width\":\"{floor(side / 3)}\",\"height\":\"{floor(side / 3)}\",\"hidden\":\"{coded}\","
    "\"class\":\"ink\"}]}]},"
    "{\"type\":\"box\",\"id\":\"confirm_miss\",\"width\":10,\"height\":10,\"at\":[\"{miss_x}\",\"{miss_y}\"],"
    "\"hidden\":\"{!missed}\",\"class\":\"{paper ? 'ink' : 'red'}\",\"style\":{\"border-radius\":5}},"
    "{\"type\":\"col\",\"width\":\"{band_w}\",\"height\":\"{band_h}\",\"at\":[\"{band_x}\",\"{band_y}\"],\"gap\":0,"
    "\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"label\",\"hidden\":\"{!title}\",\"class\":[\"l\",\"{title ? 'r{title}' : ''}\"],"
    "\"text\":\"" TITLE_TEXT "\"},"
    "{\"type\":\"label\",\"max-lines\":16,\"id\":\"confirm_hint\",\"class\":[\"l\",\"r{ask_font}\"],\"text\":\"{hint == 1 ? 'Missed: touch "
    "the square shown ({misses} of " TEXT_OF(CONFIRM_MISSES) ").' : hint == 2 ? 'Type {digits} on the setup page.' : ask}\"},"
    "{\"type\":\"label\",\"id\":\"confirm_code\",\"hidden\":\"{!coded}\",\"class\":[\"l\",\"r{code}\"],\"text\":\"{digits}\"},"
    "{\"type\":\"label\",\"max-lines\":16,\"id\":\"confirm_count\",\"class\":[\"l\",\"r{count}\"],\"text\":\"{paper ? 'E-paper refreshes "
    "slowly: wait up to 15 s.' : seconds < 0 ? '' : coded || hint == 2 ? '{seconds} s' : seconds}\"},"
    "{\"type\":\"label\",\"max-lines\":16,\"hidden\":\"{!footer}\",\"class\":[\"l\",\"{footer ? 'r{footer}' : ''}\"],"
    "\"text\":\"" FOOTER_TEXT "\"}]},"
    "{\"type\":\"box\",\"width\":130,\"height\":10,\"at\":[\"{strip_x}\",\"{strip_y}\"],\"hidden\":\"{!coded}\","
    "\"style\":{\"border-color\":\"#000000\",\"border-width\":1},\"children\":[{\"type\":\"image\",\"id\":\"confirm_strip\","
    "\"alt\":\"eight steps from black to white\",\"fit\":\"none\",\"width\":128,\"height\":8,\"at\":[50,50],\"src\":{\"data\":"
    "\"GQcAAIAACAAQAAAAAAAA//////8AAAAAAAAREVVVVVV3d///AAAiIqqqqqqqqru7/////wAAAABERFVVVVVVVd3d//8AAIiIqqqqqu7u////////"
    "AAAAAAAAERFVVVVVd3f//wAAIiKqqqqqqqq7u/////8AAAAARERVVVVVVVXd3f//AACIiKqqqqru7v///////w==\"}}]}]}}";

/* Rungs of the font ladder plus one (1 caption .. 6 display), 0 leaving the line out. */
enum { RUNG_CAPTION = 1, RUNG_LABEL, RUNG_BODY, RUNG_TITLE, RUNG_NUMERAL, RUNG_DISPLAY };
typedef struct {
    unsigned char title, ask, count, footer;
    unsigned char code;   /* the code of a board without touch, as large as fits */
} confirm_fonts_t;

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
    if (rung) {
        lv_text_get_size(&size, text, lumilang_font_rung(rung - 1), 0, 0, width, LV_TEXT_FLAG_NONE);
    }
    return size.y;
}

/* The fullest set of lines that fits the band, richest first; `coded`: a small line follows the code. */
static confirm_fonts_t pick_fonts(const char *ask, int band, int width, bool coded)
{
    static const confirm_fonts_t CHOICES[] = {
        {RUNG_TITLE, RUNG_BODY, RUNG_NUMERAL, RUNG_BODY, RUNG_DISPLAY},
        {0, RUNG_BODY, RUNG_NUMERAL, RUNG_CAPTION, RUNG_DISPLAY},
        {0, RUNG_CAPTION, RUNG_NUMERAL, 0, RUNG_NUMERAL},
        {0, RUNG_CAPTION, RUNG_TITLE, 0, RUNG_TITLE},
    };
    size_t last = sizeof(CHOICES) / sizeof(CHOICES[0]) - 1;
    for (size_t choice = 0; choice < last; choice++) {
        const confirm_fonts_t *candidate = &CHOICES[choice];
        int need = text_height(TITLE_TEXT, candidate->title, width) + text_height(ask, candidate->ask, width) +
                   text_height("0", coded ? candidate->code : candidate->count, width) +
                   (coded ? text_height("0", RUNG_CAPTION, width) : 0) +
                   text_height(FOOTER_TEXT, candidate->footer, width);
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

/* What the test asks of the person on `input`, before a miss or the switch to digits says more. */
static const char *ask_line(const confirm_ask_t *ask, confirm_input_t input)
{
    bool button = ask->later && has_keys() && !ask->fitting;   /* @req HW-144 */
    return ask->fitting ? "Press each square firmly as it appears." :
        input == CONFIRM_TOUCH ? (button ? "Touch each square as it appears, or press any key." : "Touch each square as it appears.") :
        input == CONFIRM_KEYS ? "Do you see this code? Type it on the setup page, or press any key." :
        "Do you see this code? Type it on the setup page.";
}

/* `,"key":x.xx`: the `at` percent that puts a `box` wide child's first pixel at `first` of `room`. */
static void put_at(document_text_t *out, const char *key, int first, int box, int room)
{
    int hundredths = document_hundredths(first, box, room);
    document_put(out, ",\"%s\":%d.%02d", key, hundredths / 100, hundredths % 100);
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
    confirm_fonts_t fonts = pick_fonts(asked, band, width, coded);
    document_put(out, "{\"side\":%d,\"round\":%d,\"paper\":%d,\"coded\":%d,\"ask\":\"%s\",\"digits\":\"%s\","
                 "\"title\":%d,\"ask_font\":%d,\"code\":%d,\"count\":%d,\"footer\":%d,\"band_w\":%d,\"band_h\":%d,"
                 "\"shown\":%d,\"missed\":%d,\"hint\":%d,\"misses\":%d,\"seconds\":%d",
                 side, layout.round, paper, coded, asked, ask->digits, fonts.title, fonts.ask, fonts.code,
                 coded ? RUNG_CAPTION : fonts.count, fonts.footer, width, band, (int) confirm_ask_target(ask), view->missed,
                 (int) view->hint, ask->misses, view->seconds);
    put_at(out, "left", left, side, layout.width);
    put_at(out, "right", right, side, layout.width);
    put_at(out, "top", top, side, layout.height);
    put_at(out, "bottom", bottom, side, layout.height);
    put_at(out, "band_x", (layout.width - width) / 2, width, layout.width);
    put_at(out, "band_y", band_top, band, layout.height);
    put_at(out, "strip_x", (layout.width - 128) / 2 - 1, 130, layout.width);
    put_at(out, "strip_y", band_top + band + 2, STRIP_HEIGHT + 2, layout.height);
    put_at(out, "miss_x", view->miss_x - 5, 10, layout.width);
    put_at(out, "miss_y", view->miss_y - 5, 10, layout.height);
    document_put(out, "}");
}
