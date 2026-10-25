/* @req HW-73 @req HW-106 */
#include "confirm_pattern.h"

#include <math.h>

#include "lumilang.h"
#include "lumilang_fonts.h"

#define STRIP_STEPS 8
#define STRIP_STEP_PIXELS 16
#define STRIP_PIXELS (STRIP_STEPS * STRIP_STEP_PIXELS)
#define STRIP_ROWS 4   /* the 4x4 Bayer pattern, tiled to STRIP_HEIGHT */
#define STRIP_HEIGHT (2 * STRIP_ROWS)

/* Eight steps from black to white, each a 4x4 Bayer dither of its own density: one bit per pixel, so a one-bit glass
 * shows it as drawn. */
static const uint8_t STRIP_MAP[] = {
    0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff,   /* palette: 0 black, 1 white (bytes B G R A) */
    0x00,0x00,0x00,0x00,0x00,0x00,0x11,0x11,0x55,0x55,0x55,0x55,0x77,0x77,0xff,0xff,
    0x00,0x00,0x22,0x22,0xaa,0xaa,0xaa,0xaa,0xaa,0xaa,0xbb,0xbb,0xff,0xff,0xff,0xff,
    0x00,0x00,0x00,0x00,0x44,0x44,0x55,0x55,0x55,0x55,0x55,0x55,0xdd,0xdd,0xff,0xff,
    0x00,0x00,0x88,0x88,0xaa,0xaa,0xaa,0xaa,0xee,0xee,0xff,0xff,0xff,0xff,0xff,0xff,
};

static const lv_image_dsc_t STRIP = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_I1, .w = STRIP_PIXELS, .h = STRIP_ROWS,
               .stride = STRIP_PIXELS / 8},
    .data_size = sizeof(STRIP_MAP),
    .data = STRIP_MAP,
};

/* The strip's rows, drawn STRIP_HEIGHT / STRIP_ROWS times down the object. */
static void draw_strip(lv_event_t *event)
{
    lv_area_t rows;
    lv_obj_get_coords(lv_event_get_current_target(event), &rows);
    rows.y2 = rows.y1 + STRIP_ROWS - 1;
    lv_draw_image_dsc_t image;
    lv_draw_image_dsc_init(&image);
    image.src = &STRIP;
    for (int band = 0; band < STRIP_HEIGHT / STRIP_ROWS; band++, lv_area_move(&rows, 0, STRIP_ROWS)) {
        lv_draw_image(lv_event_get_layer(event), &image, &rows);
    }
}

static const char *const TITLE = "Keep this screen setup?", *const FOOTER = "If not, the last working setup comes back.";
static const char *const PATIENCE = "E-paper refreshes slowly: wait up to 15 s.";

void confirm_pattern_paint(const confirm_pattern_t *pattern, const confirm_ask_t *ask)
{
    confirm_corner_t shown = confirm_ask_target(ask);
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        if (pattern->targets[corner]) {
            lv_obj_set_hidden(pattern->targets[corner], corner != (int) shown);
        }
    }
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font)
{
    lv_obj_t *line = lumilang_text_create(parent);
    lumilang_text_set(line, text);
    lv_obj_set_style_text_font(line, font, 0);
    lv_obj_set_style_text_color(line, lv_color_black(), 0);
    lv_obj_set_style_text_align(line, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(line, LV_PCT(100));
    return line;
}

static lv_obj_t *plain(lv_obj_t *parent, int x, int y, int width, int height)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, width, height);
    lv_obj_set_clickable(box, false);
    return box;
}

static void build_targets(confirm_pattern_t *pattern, lv_obj_t *root, const confirm_geometry_t *geometry, bool paper)
{
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        int x, y;
        confirm_corner_box(geometry, (confirm_corner_t) corner, &x, &y);
        lv_obj_t *target = plain(root, x, y, geometry->target, geometry->target);
        lv_obj_set_style_border_color(target, lv_color_black(), 0);
        lv_obj_set_style_border_width(target, geometry->target >= 40 ? 4 : 2, 0);
        lv_obj_set_style_radius(target, geometry->round ? LV_RADIUS_CIRCLE : 0, 0);
        lv_obj_t *dot = plain(target, 0, 0, geometry->target / 3, geometry->target / 3);   /* where to press */
        lv_obj_center(dot);
        lv_obj_set_style_bg_color(dot, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        pattern->targets[corner] = target;
    }
    lv_obj_t *miss = plain(root, 0, 0, 10, 10);
    lv_obj_set_style_radius(miss, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(miss, paper ? lv_color_black() : lv_color_hex(0xC62828), 0);
    lv_obj_set_style_bg_opa(miss, LV_OPA_COVER, 0);
    lv_obj_set_hidden(miss, true);
    pattern->miss = miss;
}

/* A solid mark in each corner: the glass reaches its corners, and a mirror or swap still shows in the code. */
static void build_marks(lv_obj_t *root, const confirm_geometry_t *geometry)
{
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        int x, y;
        confirm_corner_box(geometry, (confirm_corner_t) corner, &x, &y);
        lv_obj_t *mark = plain(root, x, y, geometry->target, geometry->target);
        lv_obj_set_style_bg_color(mark, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(mark, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(mark, geometry->round ? LV_RADIUS_CIRCLE : 0, 0);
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

static void build_text(confirm_pattern_t *pattern, lv_obj_t *root, const confirm_geometry_t *geometry,
                       const confirm_ask_t *ask)
{
    bool coded = ask->input != CONFIRM_TOUCH;
    int top, band, width;
    text_band(geometry, &top, &band, &width);
    if (coded) {
        band -= STRIP_HEIGHT + 6;
    }
    bool button = ask->later && has_keys() && !ask->fitting;   /* @req HW-144 */
    const char *line = ask->fitting ? "Press each square firmly as it appears." :
        ask->input == CONFIRM_TOUCH ? (button ? "Touch each square as it appears, or press any key." : "Touch each square as it appears.") :
        ask->input == CONFIRM_KEYS ? "Do you see this code? Type it on the setup page, or press any key." :
        "Do you see this code? Type it on the setup page.";
    confirm_fonts_t fonts = pick_fonts(line, band, width, coded);
    lv_obj_t *column = plain(root, (geometry->width - width) / 2, top, width, band);
    lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(column, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(column, false);
    if (fonts.title) {
        label(column, TITLE, fonts.title);
    }
    pattern->hint = label(column, line, fonts.ask);
    if (coded) {
        pattern->code = label(column, ask->digits, fonts.code);
        pattern->countdown = label(column, "", &lumilang_caption_12);
    } else {
        pattern->countdown = label(column, "", fonts.count);
    }
    if (fonts.footer) {
        label(column, FOOTER, fonts.footer);
    }
    if (coded) {
        lv_obj_t *frame = plain(root, (geometry->width - STRIP_PIXELS) / 2 - 1, top + band + 2, STRIP_PIXELS + 2, STRIP_HEIGHT + 2);
        lv_obj_set_style_border_color(frame, lv_color_black(), 0);
        lv_obj_set_style_border_opa(frame, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(frame, 1, 0);
        pattern->strip = plain(frame, 0, 0, STRIP_PIXELS, STRIP_HEIGHT);
        lv_obj_add_event_cb(pattern->strip, draw_strip, LV_EVENT_DRAW_MAIN, NULL);
    }
}

void confirm_pattern_seconds(const confirm_pattern_t *pattern, const confirm_ask_t *ask, int left, bool paper)
{
    if (paper) {
        lumilang_text_set(pattern->countdown, PATIENCE);
    } else if (ask->input == CONFIRM_TOUCH) {
        lumilang_text_format(pattern->countdown, "%d", left);
    } else {
        lumilang_text_format(pattern->countdown, "%d s", left);
    }
}

void confirm_pattern_build(confirm_pattern_t *pattern, lv_obj_t *root, const confirm_geometry_t *geometry,
                           const confirm_ask_t *ask, bool paper)
{
    *pattern = (confirm_pattern_t) {0};
    lumilang_fonts_ready();   /* the faces below are filled lazily, mono on e-paper */
    confirm_geometry_t layout = *geometry;
    if (ask->input == CONFIRM_TOUCH) {
        build_targets(pattern, root, geometry, paper);
        confirm_pattern_paint(pattern, ask);
    } else {
        layout.target = geometry->target / 3 > 8 ? geometry->target / 3 : 8;
        build_marks(root, &layout);
    }
    build_text(pattern, root, &layout, ask);
}
