/* UI-176: the LVGL blend and recolour paths the small image may drop, drawn against goldens. A LumiLang document asks for none of them
 * (no blend mode, no A8 or premultiplied layer, no recolour or colour key), so the draw layer is driven directly.
 * Each case runs in a child (a build that cut its path asserts, which kills the process) and reports a hash of the frame it drew.
 * test_lvgl_patches.py runs it, test_lvgl_flags.py reads each line's [flag], or [flag+flag] where either cuts it; with --print it writes the goldens table (test_lvgl_paths_goldens.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lvgl.h"
#include "lvgl_private.h"

#define FRAME_WIDTH 64
#define FRAME_HEIGHT 48
#define SIDE 16

typedef enum { TO_RGB565, TO_SWAPPED, TO_ARGB_LAYER, TO_PREMULTIPLIED_LAYER, TO_A8_LAYER } destination_t;
typedef enum { FROM_RGB565, FROM_ARGB8888, FROM_RGB565A8, FROM_A8, FROM_RECT } source_t;
typedef enum { PLAIN, TURNED, RECOLOURED, RECOLOURED_HALF, COLOUR_KEYED, KEYED_AND_RECOLOURED } look_t;

typedef struct {
    destination_t destination;
    source_t source;
    look_t look;
    lv_blend_mode_t mode;
} test_case_t;

static const char *const DESTINATION_NAME[] = { "RGB565 display", "byte-swapped RGB565 display", "ARGB8888 layer", "premultiplied ARGB8888 layer", "A8 layer" };
static const char *const SOURCE_NAME[] = { "RGB565 picture", "ARGB8888 picture", "RGB565A8 picture", "A8 picture", "rounded box" };
static const char *const LOOK_NAME[] = { "plain", "turned and scaled", "recoloured", "half recoloured", "colour keyed", "colour keyed and recoloured" };
static const char *const MODE_NAME[] = { "normal", "additive", "subtractive", "multiply", "difference" };

static uint16_t frame_buffer[FRAME_WIDTH * FRAME_HEIGHT];
static uint16_t rgb565_picture[SIDE * SIDE];
static uint8_t translucent_picture[SIDE * SIDE * 4];
static uint8_t rgb565a8_picture[SIDE * SIDE * 3];
static uint8_t a8_picture[SIDE * SIDE];

static test_case_t current;
static bool drawing;

static void fill_pictures(void)
{
    for (int y = 0; y < SIDE; y++)
        for (int x = 0; x < SIDE; x++) {
            int index = y * SIDE + x;
            lv_color_t colour = lv_color_make(x * 16, 255 - y * 16, (x + y) * 8);
            uint8_t alpha = 255 - x * 12;
            rgb565_picture[index] = lv_color_to_u16(colour);
            translucent_picture[index * 4 + 0] = colour.blue;
            translucent_picture[index * 4 + 1] = colour.green;
            translucent_picture[index * 4 + 2] = colour.red;
            translucent_picture[index * 4 + 3] = alpha;
            memcpy(rgb565a8_picture + index * 2, &rgb565_picture[index], 2);
            rgb565a8_picture[SIDE * SIDE * 2 + index] = alpha;
            a8_picture[index] = alpha;
        }
}

static const lv_image_dsc_t *picture_of(source_t source)
{
    static lv_image_dsc_t pictures[4];
    static const lv_color_format_t formats[] = { LV_COLOR_FORMAT_RGB565, LV_COLOR_FORMAT_ARGB8888, LV_COLOR_FORMAT_RGB565A8, LV_COLOR_FORMAT_A8 };
    static const uint8_t *const data[] = { (const uint8_t *) rgb565_picture, translucent_picture, rgb565a8_picture, a8_picture };
    static const uint32_t bytes[] = { sizeof rgb565_picture, sizeof translucent_picture, sizeof rgb565a8_picture, sizeof a8_picture };
    static const uint32_t stride[] = { SIDE * 2, SIDE * 4, SIDE * 2, SIDE };
    lv_image_dsc_t *picture = &pictures[source];
    picture->header.magic = LV_IMAGE_HEADER_MAGIC;
    picture->header.cf = formats[source];
    picture->header.w = SIDE;
    picture->header.h = SIDE;
    picture->header.stride = stride[source];
    picture->data = data[source];
    picture->data_size = bytes[source];
    return picture;
}

static void draw_source(lv_layer_t *layer, const test_case_t *test)
{
    lv_area_t box = { 20, 14, 20 + SIDE - 1, 14 + SIDE - 1 };
    if (test->source == FROM_RECT) {
        lv_draw_rect_dsc_t backing_box;
        lv_draw_rect_dsc_init(&backing_box);
        backing_box.bg_color = lv_color_make(200, 40, 90);
        backing_box.bg_opa = LV_OPA_70;
        backing_box.radius = 5;
        lv_draw_rect(layer, &backing_box, &box);
        return;
    }
    static const lv_image_colorkey_t key = { .low = { 0, 0, 0 }, .high = { 130, 255, 255 } };
    lv_draw_image_dsc_t image;
    lv_draw_image_dsc_init(&image);
    image.src = picture_of(test->source);
    image.blend_mode = test->mode;
    if (test->look == TURNED) {
        image.rotation = 300;
        image.scale_x = image.scale_y = 400;
        image.pivot = (lv_point_t) { SIDE / 2, SIDE / 2 };
    }
    if (test->look == RECOLOURED || test->look == KEYED_AND_RECOLOURED) image.recolor_opa = LV_OPA_COVER;
    if (test->look == RECOLOURED_HALF) image.recolor_opa = LV_OPA_50;
    if (test->look == COLOUR_KEYED || test->look == KEYED_AND_RECOLOURED) image.colorkey = &key;
    image.recolor = lv_color_make(20, 220, 60);   /* an A8 picture takes this as its colour */
    lv_draw_image(layer, &image, &box);
}

static void draw_event(lv_event_t *event)
{
    if (!drawing) return;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t whole = { 0, 0, FRAME_WIDTH - 1, FRAME_HEIGHT - 1 };
    lv_color_format_t format = LV_COLOR_FORMAT_ARGB8888;
    switch (current.destination) {
    case TO_RGB565:
    case TO_SWAPPED:
        draw_source(layer, &current);
        return;
    case TO_ARGB_LAYER: format = LV_COLOR_FORMAT_ARGB8888; break;
    case TO_PREMULTIPLIED_LAYER: format = LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED; break;
    case TO_A8_LAYER: format = LV_COLOR_FORMAT_A8; break;
    }
    lv_layer_t *own = lv_draw_layer_create(layer, format, &whole);
    lv_draw_rect_dsc_t backdrop;   /* what the source blends over inside the layer */
    lv_draw_rect_dsc_init(&backdrop);
    backdrop.bg_color = lv_color_make(60, 160, 70);
    backdrop.bg_opa = LV_OPA_80;
    backdrop.radius = 6;
    lv_area_t inner = { 12, 8, 50, 38 };
    lv_draw_rect(own, &backdrop, &inner);
    draw_source(own, &current);
    lv_draw_image_dsc_t blit;
    lv_draw_image_dsc_init(&blit);
    blit.src = own;
    blit.recolor = lv_color_make(250, 120, 20);   /* an A8 layer is a mask: this is its colour */
    lv_draw_layer(layer, &blit, &whole);
}

static uint32_t hash_frame(void)
{
    uint32_t hash = 2166136261u;
    const uint8_t *bytes = (const uint8_t *) frame_buffer;
    for (size_t index = 0; index < sizeof frame_buffer; index++) hash = (hash ^ bytes[index]) * 16777619u;
    return hash;
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void) area;
    (void) pixels;
    lv_display_flush_ready(display);
}

/* In a child: the hash of the backdrop alone, then of the backdrop with the case drawn over it. */
static void run_child(const test_case_t *test, int write_end)
{
    if (!freopen("/dev/null", "w", stderr)) _exit(4);   /* a cut path's assert report is an outcome, not noise */
    current = *test;
    fill_pictures();
    lv_init();
    lv_display_t *display = lv_display_create(FRAME_WIDTH, FRAME_HEIGHT);
    lv_display_set_color_format(display, test->destination == TO_SWAPPED ? LV_COLOR_FORMAT_RGB565_SWAPPED : LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, frame_buffer, NULL, sizeof frame_buffer, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush);
    lv_obj_t *screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_make(70, 90, 200), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);   /* no theme: a screen is transparent over an empty buffer otherwise */
    lv_obj_add_event_cb(screen, draw_event, LV_EVENT_DRAW_MAIN_END, NULL);
    uint32_t hashes[2];
    for (int pass = 0; pass < 2; pass++) {
        drawing = pass == 1;
        lv_obj_invalidate(screen);
        lv_refr_now(NULL);
        hashes[pass] = hash_frame();
    }
    if (write(write_end, hashes, sizeof hashes) != (ssize_t) sizeof hashes) _exit(5);
    _exit(0);
}

typedef enum { TRAPPED, DREW, FAILED } outcome_t;

static outcome_t run_case(const test_case_t *test, uint32_t hashes[2])
{
    int pipe_ends[2];
    fflush(stdout);
    if (pipe(pipe_ends)) return FAILED;
    pid_t child = fork();
    if (child == 0) {
        close(pipe_ends[0]);
        run_child(test, pipe_ends[1]);
    }
    close(pipe_ends[1]);
    int status = 0;
    bool ended = child > 0 && waitpid(child, &status, 0) == child;
    bool got = ended && WIFEXITED(status) && WEXITSTATUS(status) == 0 && read(pipe_ends[0], hashes, 2 * sizeof hashes[0]) == 2 * (ssize_t) sizeof hashes[0];
    close(pipe_ends[0]);
    if (ended && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT) return TRAPPED;
    return got ? DREW : FAILED;
}

static size_t build_cases(test_case_t *cases)
{
    size_t count = 0;
    static const destination_t blend_destinations[] = { TO_RGB565, TO_SWAPPED, TO_ARGB_LAYER };
    static const source_t blend_sources[] = { FROM_RGB565, FROM_ARGB8888, FROM_RGB565A8, FROM_A8 };
    for (size_t destination_index = 0; destination_index < 3; destination_index++)
        for (size_t source_index = 0; source_index < 4; source_index++)
            for (look_t look = PLAIN; look <= TURNED; look++)
                for (lv_blend_mode_t mode = LV_BLEND_MODE_NORMAL; mode <= LV_BLEND_MODE_DIFFERENCE; mode++)
                    if (mode == LV_BLEND_MODE_NORMAL || blend_sources[source_index] != FROM_A8)   /* an A8 picture blends as a colour, which has no modes */
                        cases[count++] = (test_case_t) { blend_destinations[destination_index], blend_sources[source_index], look, mode };
    static const destination_t layer_destinations[] = { TO_PREMULTIPLIED_LAYER, TO_A8_LAYER };
    for (size_t destination_index = 0; destination_index < 2; destination_index++)
        for (source_t source = FROM_RGB565; source <= FROM_RECT; source++)
            if (source != FROM_A8) cases[count++] = (test_case_t) { layer_destinations[destination_index], source, PLAIN, LV_BLEND_MODE_NORMAL };
    for (source_t source = FROM_RGB565; source <= FROM_A8; source++)
        for (look_t look = RECOLOURED; look <= KEYED_AND_RECOLOURED; look++) {
            if (source == FROM_A8 && look >= COLOUR_KEYED) continue;   /* an A8 picture has no colour to key */
            cases[count++] = (test_case_t) { TO_RGB565, source, look, LV_BLEND_MODE_NORMAL };
            cases[count++] = (test_case_t) { TO_ARGB_LAYER, source, look, LV_BLEND_MODE_NORMAL };
        }
    for (source_t source = FROM_RGB565; source <= FROM_ARGB8888; source++) {
        cases[count++] = (test_case_t) { TO_RGB565, source, COLOUR_KEYED, LV_BLEND_MODE_NORMAL };
        cases[count++] = (test_case_t) { TO_SWAPPED, source, RECOLOURED, LV_BLEND_MODE_NORMAL };
    }
    return count;
}

static void case_name(const test_case_t *test, char *name, size_t size)
{
    if (test->look >= RECOLOURED || test->destination >= TO_PREMULTIPLIED_LAYER)
        snprintf(name, size, "%s %s onto %s", LOOK_NAME[test->look], SOURCE_NAME[test->source], DESTINATION_NAME[test->destination]);
    else
        snprintf(name, size, "%s %s of a %s onto %s", MODE_NAME[test->mode], test->look == TURNED ? "turned" : "plain", SOURCE_NAME[test->source], DESTINATION_NAME[test->destination]);
}

/* The PANEL_LVGL_<FLAG> (panel/BUILD-FLAGS.md) whose off build cuts this case; "always" for a case no flag cuts. */
static const char *flag_of(const test_case_t *test)
{
    if (test->destination == TO_PREMULTIPLIED_LAYER) return "PREMULTIPLIED";
    if (test->destination == TO_A8_LAYER) return "A8_TARGET";
    const bool swapped = test->destination == TO_SWAPPED;
    if (test->look >= RECOLOURED) return test->source == FROM_A8 ? (swapped ? "SWAP_RGB565" : "always") : swapped ? "RECOLOUR+SWAP_RGB565" : "RECOLOUR";   /* an A8 picture in a colour is no recolour path */
    if (test->mode == LV_BLEND_MODE_NORMAL) return swapped ? "SWAP_RGB565" : "always";
    return swapped ? "BLEND_MODES+SWAP_RGB565" : "BLEND_MODES";   /* two flags cut it: it fails when either is off */
}

static const struct { const char *name; uint32_t hash; } GOLDEN[] = {
#include "test_lvgl_paths_goldens.h"
};

/* What is wrong with a drawn case, or NULL. The normal mode of a group comes first, so its hash is the one a blend mode must differ from. */
static const char *verdict_of(const test_case_t *test, const char *name, outcome_t outcome, const uint32_t hashes[2])
{
    static uint32_t normal_hash;
    if (outcome != DREW) return outcome == TRAPPED ? "asserts: this build cut the path" : "the child failed";
    const uint32_t *golden = NULL;
    for (size_t row = 0; row < sizeof GOLDEN / sizeof GOLDEN[0]; row++)
        if (!strcmp(GOLDEN[row].name, name)) golden = &GOLDEN[row].hash;
    if (!golden) return "has no golden";
    if (hashes[1] == hashes[0]) return "drew nothing";
    if (hashes[1] != *golden) return "differs from its golden";
    if (test->mode == LV_BLEND_MODE_NORMAL) normal_hash = hashes[1];
    else if (hashes[1] == normal_hash) return "draws what the normal mode draws";   /* it did not blend */
    return NULL;
}

int main(int argc, char **argv)
{
    static test_case_t cases[256];
    size_t count = build_cases(cases);
    bool print = argc > 1 && !strcmp(argv[1], "--print");
    int failures = 0;
    for (size_t index = 0; index < count; index++) {
        char name[160];
        uint32_t hashes[2] = { 0, 0 };
        case_name(&cases[index], name, sizeof name);
        outcome_t outcome = run_case(&cases[index], hashes);
        if (print) {
            if (outcome == DREW) printf("    { \"%s\", 0x%08x },\n", name, hashes[1]);
            else failures++;
            continue;
        }
        const char *verdict = verdict_of(&cases[index], name, outcome, hashes);
        printf("%s  [%s] %s%s%s\n", verdict ? "FAIL" : "ok  ", flag_of(&cases[index]), name, verdict ? ": " : "", verdict ? verdict : "");
        failures += verdict != NULL;
    }
    if (!print) printf("%zu paths drawn, %d failed\n", count, failures);
    return failures ? 1 : 0;
}
