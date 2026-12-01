/* @req HW-70 @req HW-93 @req HW-191. Area, pixel order and touch for every rotation, the touch-only keys; the path choice per rotation and the log line; the PPA blocks.
 * cc -Wall -Wextra -Werror -o test_board_io_orient test_board_io_orient.c ../board_io_orient.c -I../include */
#include "board_io_orient.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition, ...)                                   \
    do {                                                        \
        if (!(condition)) {                                     \
            failures++;                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);         \
            printf(__VA_ARGS__);                                \
            printf("\n");                                       \
        }                                                       \
    } while (0)

enum { WIDTH = 7, HEIGHT = 4 };   /* a panel small enough to walk every pixel of */

static const int DEGREES[] = {0, 90, 180, 270};

static board_io_area_t point(int x, int y)
{
    return (board_io_area_t) {x, y, x, y};
}

/* The panel's width x height as the picture at `degrees` sees it. */
static void shown_size(int degrees, int *width, int *height)
{
    *width = degrees % 180 ? HEIGHT : WIDTH;
    *height = degrees % 180 ? WIDTH : HEIGHT;
}

/* Every picture pixel at `degrees` lands on its own panel pixel, inside the panel. */
static void area_covers_the_panel_once(int degrees)
{
    int width, height, hits[HEIGHT][WIDTH] = {{0}};
    shown_size(degrees, &width, &height);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            board_io_area_t landed = board_io_area_turned(point(x, y), degrees, WIDTH, HEIGHT);
            bool inside = landed.x1 >= 0 && landed.x1 < WIDTH && landed.y1 >= 0 && landed.y1 < HEIGHT;
            CHECK(landed.x1 == landed.x2 && landed.y1 == landed.y2, "%d: a point stays a point", degrees);
            CHECK(inside, "%d: (%d,%d) lands outside at (%d,%d)", degrees, x, y, landed.x1, landed.y1);
            hits[inside ? landed.y1 : 0][inside ? landed.x1 : 0] += inside;
        }
    }
    for (int y = 0; y < HEIGHT; y++) {
        for (int x = 0; x < WIDTH; x++) {
            CHECK(hits[y][x] == 1, "%d: panel pixel (%d,%d) hit %d times", degrees, x, y, hits[y][x]);
        }
    }
}

static void areas_cover_the_panel_once(void)
{
    for (int index = 0; index < 4; index++) {
        area_covers_the_panel_once(DEGREES[index]);
    }
    /* Clockwise: the picture's top-left lands top-right at 90, bottom-right at 180, bottom-left at 270. */
    board_io_area_t corner = board_io_area_turned(point(0, 0), 90, WIDTH, HEIGHT);
    CHECK(corner.x1 == WIDTH - 1 && corner.y1 == 0, "90: top-left lands at (%d,%d)", corner.x1, corner.y1);
    corner = board_io_area_turned(point(0, 0), 180, WIDTH, HEIGHT);
    CHECK(corner.x1 == WIDTH - 1 && corner.y1 == HEIGHT - 1, "180: top-left lands at (%d,%d)", corner.x1, corner.y1);
    corner = board_io_area_turned(point(0, 0), 270, WIDTH, HEIGHT);
    CHECK(corner.x1 == 0 && corner.y1 == HEIGHT - 1, "270: top-left lands at (%d,%d)", corner.x1, corner.y1);
}

/* A partial area's pixels, turned, sit where their own one-pixel areas land. */
static void pixels_follow_their_area(void)
{
    const board_io_area_t area = {1, 1, 3, 2};   /* 3 x 2, inside every shown size */
    int area_width = area.x2 - area.x1 + 1, area_height = area.y2 - area.y1 + 1;
    for (int index = 0; index < 4; index++) {
        int degrees = DEGREES[index];
        uint16_t source[6], target[6] = {0};
        for (int pixel = 0; pixel < 6; pixel++) {
            source[pixel] = (uint16_t) (0x100 + pixel);
        }
        uint16_t original[6];
        memcpy(original, source, sizeof original);
        uint16_t copied[6] = {0};
        board_io_pixels_turned(source, copied, area_width, area_height, degrees);
        board_io_pixels_turned(source, degrees == 180 ? NULL : target, area_width, area_height, degrees);
        const uint16_t *landed_pixels = degrees == 90 || degrees == 270 ? target : source;
        CHECK(degrees == 0 || !memcmp(copied, landed_pixels, sizeof copied), "%d: a copy lands as the turn does",
              degrees);
        board_io_area_t landed = board_io_area_turned(area, degrees, WIDTH, HEIGHT);
        int landed_width = landed.x2 - landed.x1 + 1;
        CHECK(landed_width * (landed.y2 - landed.y1 + 1) == 6, "%d: the area keeps its size", degrees);
        for (int row = 0; row < area_height; row++) {
            for (int column = 0; column < area_width; column++) {
                board_io_area_t one = board_io_area_turned(point(area.x1 + column, area.y1 + row), degrees, WIDTH,
                                                           HEIGHT);
                int at = (one.y1 - landed.y1) * landed_width + (one.x1 - landed.x1);
                CHECK(at >= 0 && at < 6 && landed_pixels[at] == original[row * area_width + column],
                      "%d: pixel (%d,%d) is not where its area lands", degrees, column, row);
            }
        }
    }
}

/* esp_lcd_touch's order, against maxima one under the frame so the arithmetic is exact. */
static void touch_applied(board_io_flip_t flip, int raw_width, int raw_height, int *x, int *y)
{
    int tx = flip.mirror_x ? raw_width - 1 - *x : *x, ty = flip.mirror_y ? raw_height - 1 - *y : *y;
    *x = flip.swap_xy ? ty : tx;
    *y = flip.swap_xy ? tx : ty;
}

/* A tap on a drawn pixel reads as that pixel, for every mounting and shown rotation: touch is upright at the
 * mounting rotation and turned by mount - shown. The P4 7B: mounted 180, shown 180, touch as reported. */
static void a_tap_lands_on_what_is_drawn(void)
{
    const board_io_flip_t plain = {false, false, false};
    for (int mount_index = 0; mount_index < 4; mount_index++) {
        for (int shown_index = 0; shown_index < 4; shown_index++) {
            int mount = DEGREES[mount_index], shown = DEGREES[shown_index], width, height, raw_width, raw_height;
            shown_size(shown, &width, &height);
            shown_size(mount, &raw_width, &raw_height);
            board_io_flip_t touch = board_io_flip_turned(plain, mount - shown);
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++) {
                    board_io_area_t glass = board_io_area_turned(point(x, y), shown, WIDTH, HEIGHT);
                    /* The touch layer reads the glass as the picture at `mount` would be drawn on it. */
                    int tap_x = -1, tap_y = -1;
                    for (int raw_y = 0; raw_y < raw_height; raw_y++) {
                        for (int raw_x = 0; raw_x < raw_width; raw_x++) {
                            board_io_area_t under = board_io_area_turned(point(raw_x, raw_y), mount, WIDTH, HEIGHT);
                            if (under.x1 == glass.x1 && under.y1 == glass.y1) {
                                tap_x = raw_x;
                                tap_y = raw_y;
                            }
                        }
                    }
                    touch_applied(touch, raw_width, raw_height, &tap_x, &tap_y);
                    CHECK(tap_x == x && tap_y == y, "mounted %d shown %d: a tap on (%d,%d) reads (%d,%d)", mount,
                          shown, x, y, tap_x, tap_y);
                }
            }
        }
    }
    board_io_flip_t mounted = board_io_flip_turned(plain, 180 - 180);
    CHECK(!mounted.swap_xy && !mounted.mirror_x && !mounted.mirror_y, "the P4 7B at its mount: touch unmirrored");
}

/* A glass pixel's picture pixel at `mount`: board_io_area_turned()'s inverse. */
static board_io_area_t under_glass(int x, int y, int mount, int width, int height)
{
    switch (mount) {
    case 90:
        return point(y, width - 1 - x);
    case 180:
        return point(width - 1 - x, height - 1 - y);
    case 270:
        return point(height - 1 - y, x);
    default:
        return point(x, y);
    }
}

static void under_glass_inverts_the_turn(void)
{
    for (int index = 0; index < 4; index++) {
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++) {
                board_io_area_t under = under_glass(x, y, DEGREES[index], WIDTH, HEIGHT);
                board_io_area_t back = board_io_area_turned(under, DEGREES[index], WIDTH, HEIGHT);
                CHECK(back.x1 == x && back.y1 == y, "%d: glass (%d,%d) is under (%d,%d), which lands (%d,%d)", DEGREES[index], x, y,
                      under.x1, under.y1, back.x1, back.y1);
            }
        }
    }
}

/* @req HW-191. The touch-only keys. RULE_AS_BUILT is the panel's; the others are wrong on purpose, so the oracle is seen to fail. */
typedef enum { RULE_AS_BUILT, RULE_KEYS_AFTER_THE_TURN, RULE_FRAME_FROM_THE_PICTURE } touch_rule_t;
typedef struct {
    int width, height;
} glass_t;

static unsigned flip_bits(board_io_flip_t flip)
{
    return (flip.swap_xy ? 4u : 0) | (flip.mirror_x ? 2u : 0) | (flip.mirror_y ? 1u : 0);
}

static board_io_flip_t flip_of(unsigned bits)
{
    return (board_io_flip_t) {(bits & 4) != 0, (bits & 2) != 0, (bits & 1) != 0};
}

/* Whether every sampled tap of the picture shown at `shown` reads as the pixel under the finger, for a controller whose own
 * frame is the picture at `mount` put through `frame` (esp_lcd_touch's order), `wiring` and the keys `flipped`. */
static bool taps_land(glass_t glass, bool all_pixels, int mount, int shown, board_io_flip_t wiring, board_io_flip_t frame,
                      board_io_flip_t flipped, touch_rule_t rule)
{
    int mount_width = mount % 180 ? glass.height : glass.width, mount_height = mount % 180 ? glass.width : glass.height;
    int shown_width = shown % 180 ? glass.height : glass.width, shown_height = shown % 180 ? glass.width : glass.height;
    board_io_flip_t touch = board_io_touch_flip(wiring, flipped, mount, shown);
    if (rule == RULE_KEYS_AFTER_THE_TURN) {
        board_io_flip_t turned = board_io_flip_turned(wiring, mount - shown);
        touch = flip_of(flip_bits(turned) ^ flip_bits(flipped));
    }
    bool across = board_io_touch_across(rule == RULE_FRAME_FROM_THE_PICTURE ? wiring.swap_xy : wiring.swap_xy != flipped.swap_xy, mount);
    int maximum_x = across ? glass.height : glass.width, maximum_y = across ? glass.width : glass.height;
    const int corners[][2] = {{0, 0}, {shown_width - 1, 0}, {shown_width - 1, shown_height - 1}, {0, shown_height - 1},
                              {shown_width / 3, shown_height * 2 / 3}};
    int samples = all_pixels ? shown_width * shown_height : 5;
    for (int sample = 0; sample < samples; sample++) {
        int x = all_pixels ? sample % shown_width : corners[sample][0], y = all_pixels ? sample / shown_width : corners[sample][1];
        board_io_area_t on_glass = board_io_area_turned(point(x, y), shown, glass.width, glass.height);
        board_io_area_t under = under_glass(on_glass.x1, on_glass.y1, mount, glass.width, glass.height);
        int raw_x = under.x1, raw_y = under.y1;
        touch_applied(frame, mount_width, mount_height, &raw_x, &raw_y);
        touch_applied(touch, maximum_x, maximum_y, &raw_x, &raw_y);
        if (raw_x != x || raw_y != y) {
            return false;
        }
    }
    return true;
}

/* The settings of the three keys, one bit each (flip_bits order), that land every tap. */
static unsigned settings_that_land(glass_t glass, bool all_pixels, int mount, int shown, board_io_flip_t wiring,
                                   board_io_flip_t frame, touch_rule_t rule)
{
    unsigned landing = 0;
    for (unsigned keys = 0; keys < 8; keys++) {
        landing |= taps_land(glass, all_pixels, mount, shown, wiring, frame, flip_of(keys), rule) ? 1u << keys : 0;
    }
    return landing;
}

/* How often, over every mounting, picture wiring and controller frame, the settings that land are not exactly one, or are not
 * the same one at the four shown rotations. */
static int touch_key_faults(glass_t glass, bool all_pixels, touch_rule_t rule)
{
    int faults = 0;
    for (int mount_index = 0; mount_index < 4; mount_index++) {
        for (unsigned wiring_bits = 0; wiring_bits < 8; wiring_bits++) {
            for (unsigned frame_bits = 0; frame_bits < 8; frame_bits++) {
                unsigned first = 0;
                for (int shown_index = 0; shown_index < 4; shown_index++) {
                    unsigned landing = settings_that_land(glass, all_pixels, DEGREES[mount_index], DEGREES[shown_index],
                                                          flip_of(wiring_bits), flip_of(frame_bits), rule);
                    bool one = landing && !(landing & (landing - 1));
                    faults += !one || (shown_index && landing != first);
                    first = shown_index ? first : landing;
                }
            }
        }
    }
    return faults;
}

/* With no key set the touch is read as before the keys, whatever the wiring, mounting and rotation. */
static void no_key_leaves_the_touch_as_it_was(void)
{
    for (unsigned wiring_bits = 0; wiring_bits < 8; wiring_bits++) {
        for (int mount_index = 0; mount_index < 4; mount_index++) {
            for (int shown_index = 0; shown_index < 4; shown_index++) {
                board_io_flip_t now = board_io_touch_flip(flip_of(wiring_bits), flip_of(0), DEGREES[mount_index], DEGREES[shown_index]);
                board_io_flip_t before = board_io_flip_turned(flip_of(wiring_bits), DEGREES[mount_index] - DEGREES[shown_index]);
                CHECK(flip_bits(now) == flip_bits(before), "wiring %u mounted %d shown %d: the touch moved with no key set", wiring_bits,
                      DEGREES[mount_index], DEGREES[shown_index]);
            }
        }
    }
}

/* @req HW-191. A controller that reports the glass's own 720x1280 frame under a landscape mount (the second Tab5's suspected
 * fault) needs swap and mirror x, derived by hand, at every shown rotation; the axis maxima follow the swap. */
static void a_native_frame_controller_needs_swap_and_mirror_x(void)
{
    const glass_t tab5 = {720, 1280};
    const board_io_flip_t plain = {false, false, false}, native_frame = {true, false, true};
    for (int shown_index = 0; shown_index < 4; shown_index++) {
        unsigned landing = settings_that_land(tab5, false, 90, DEGREES[shown_index], plain, native_frame, RULE_AS_BUILT);
        CHECK(landing == 1u << flip_bits((board_io_flip_t) {true, true, false}), "shown %d: settings %#x, not swap and mirror x",
              DEGREES[shown_index], landing);
    }
    CHECK(!board_io_touch_across(true, 90) && board_io_touch_across(false, 90) && board_io_touch_across(true, 0) &&
              !board_io_touch_across(false, 0) && board_io_touch_across(false, 270) && !board_io_touch_across(true, 270),
          "the maxima's frame: a swap and a quarter turn cancel");
}

static void touch_keys_find_every_frame(void)
{
    const glass_t small = {WIDTH, HEIGHT}, tab5 = {720, 1280};
    CHECK(touch_key_faults(small, true, RULE_AS_BUILT) == 0, "a small glass: some frame has no, or no steady, setting");
    CHECK(touch_key_faults(tab5, false, RULE_AS_BUILT) == 0, "a 720x1280 glass: some frame has no, or no steady, setting");
    CHECK(touch_key_faults(small, true, RULE_KEYS_AFTER_THE_TURN) > 0, "the keys turned over after the turn must fail the oracle");
    CHECK(touch_key_faults(small, true, RULE_FRAME_FROM_THE_PICTURE) > 0, "maxima from the picture's swap alone must fail the oracle");
}

/* @req HW-191. board_io_touch_read() against the oracle above: the settings that land every tap are the oracle's. esp_lcd_touch
 * mirrors against the maximum itself, where the oracle's maxima are one under, so a tap may land a pixel off. */
static bool reads_land(glass_t glass, int mount, int shown, board_io_flip_t wiring, board_io_flip_t frame, board_io_flip_t flipped)
{
    int mount_width = mount % 180 ? glass.height : glass.width, mount_height = mount % 180 ? glass.width : glass.height;
    int shown_width = shown % 180 ? glass.height : glass.width, shown_height = shown % 180 ? glass.width : glass.height;
    const int taps[][2] = {{0, 0}, {shown_width - 1, 0}, {shown_width - 1, shown_height - 1}, {0, shown_height - 1},
                           {shown_width / 3, shown_height * 2 / 3}};
    for (int tap = 0; tap < 5; tap++) {
        board_io_area_t on_glass = board_io_area_turned(point(taps[tap][0], taps[tap][1]), shown, glass.width, glass.height);
        board_io_area_t under = under_glass(on_glass.x1, on_glass.y1, mount, glass.width, glass.height);
        int x = under.x1, y = under.y1;
        touch_applied(frame, mount_width, mount_height, &x, &y);
        board_io_touch_read(wiring, flipped, mount, shown, glass.width, glass.height, &x, &y);
        if (abs(x - taps[tap][0]) > 1 || abs(y - taps[tap][1]) > 1) {
            return false;
        }
    }
    return true;
}

static void reading_follows_the_oracle(void)
{
    const glass_t glasses[] = {{480, 320}, {720, 1280}};
    int faults = 0;
    for (int glass = 0; glass < 2; glass++) {
        for (int mount = 0; mount < 4; mount++) {
            for (int shown = 0; shown < 4; shown++) {
                for (unsigned wiring = 0; wiring < 8; wiring++) {
                    for (unsigned frame = 0; frame < 8; frame++) {
                        for (unsigned keys = 0; keys < 8; keys++) {
                            faults += reads_land(glasses[glass], DEGREES[mount], DEGREES[shown], flip_of(wiring), flip_of(frame), flip_of(keys)) !=
                                      taps_land(glasses[glass], false, DEGREES[mount], DEGREES[shown], flip_of(wiring), flip_of(frame), flip_of(keys),
                                                RULE_AS_BUILT);
                        }
                    }
                }
            }
        }
    }
    CHECK(faults == 0, "board_io_touch_read() lands the taps of %d settings otherwise than the oracle", faults);
    int x = 700, y = 10;
    board_io_touch_read(flip_of(0), flip_of(2), 0, 0, 480, 320, &x, &y);
    CHECK(x == ((480 - 700) & 0xffff) && y == 10, "a point past a mirror's maximum wraps in 16 bits, as esp_lcd_touch's does: %d", x);
}

/* A touch somewhere on the glass, wired as the picture, that the keys `keys` read inside the full-width row at `top` of `height`. */
static bool row_reachable(glass_t glass, unsigned keys, int top, int height)
{
    for (int y = 0; y < glass.height; y++) {
        for (int x = 0; x < glass.width; x++) {
            int read_x = x, read_y = y;
            board_io_touch_read(flip_of(0), flip_of(keys), 0, 0, glass.width, glass.height, &read_x, &read_y);
            if (read_x >= 0 && read_x < glass.width && read_y >= top && read_y < top + height) {
                return true;
            }
        }
    }
    return false;
}

/* How many of the eight settings of the keys leave the full-width row at `top`, 50 high, out of every touch's reach. */
static int settings_missing_row(glass_t glass, int top)
{
    int missing = 0;
    for (unsigned keys = 0; keys < 8; keys++) {
        missing += !row_reachable(glass, keys, top, 50);
    }
    return missing;
}

/* The Settings row "Touch test" is one full-width row. Where the keys in force are wrong some touch still lands on it, at any height
 * on a landscape or square picture; on a portrait one only inside [height - width + 1, width), as a transposed touch's other axis is
 * the short side, mirrored against the long. */
static void a_full_width_row_is_reachable(void)
{
    const glass_t landscape = {1280, 720}, square = {480, 480}, portrait = {720, 1280};
    CHECK(settings_missing_row(landscape, 0) == 0 && settings_missing_row(landscape, 335) == 0 && settings_missing_row(landscape, 670) == 0,
          "a landscape picture: a row at the top, middle or bottom is out of reach of a setting");
    CHECK(settings_missing_row(square, 0) == 0 && settings_missing_row(square, 215) == 0 && settings_missing_row(square, 430) == 0,
          "a square picture: a row at the top, middle or bottom is out of reach of a setting");
    CHECK(settings_missing_row(portrait, 1280 - 720 + 1) == 0, "a portrait picture: the row inside the band is out of reach of a setting");
    CHECK(settings_missing_row(portrait, 0) > 0 && settings_missing_row(portrait, 1230) > 0,
          "a portrait picture: a row at the top or the bottom is reachable under every setting, which the band's arithmetic says it is not");
}

/* Four quarter turns return any triple, and each is a rotation (an even number of reflections), never a mirror. */
static void quarter_turns_stay_rotations(void)
{
    for (int bits = 0; bits < 8; bits++) {
        board_io_flip_t start = {(bits & 4) != 0, (bits & 2) != 0, (bits & 1) != 0};
        int parity = start.swap_xy + start.mirror_x + start.mirror_y;
        board_io_flip_t turned = start;
        for (int turn = 1; turn <= 4; turn++) {
            turned = board_io_flip_turned(turned, 90);
            int now = turned.swap_xy + turned.mirror_x + turned.mirror_y;
            CHECK((now - parity) % 2 == 0, "triple %d, turn %d: a reflection", bits, turn);
        }
        CHECK(!memcmp(&turned, &start, sizeof start), "triple %d: four turns do not return", bits);
        board_io_flip_t back = board_io_flip_turned(board_io_flip_turned(start, 90), -90);
        CHECK(!memcmp(&back, &start, sizeof start), "triple %d: -90 does not undo 90", bits);
    }
}

static void paths_and_the_line(void)
{
    const char *reason = NULL;
    CHECK(!strcmp(board_io_rotation_path("dsi", "auto", false, &reason), "cpu") && strstr(reason, "dsi"), "dsi without a PPA: cpu");
    CHECK(!strcmp(board_io_rotation_path("dsi", "auto", true, &reason), "ppa") && strstr(reason, "PPA"), "dsi with a PPA: ppa");
    CHECK(!strcmp(board_io_rotation_path("rgb", "", false, &reason), "cpu") && strstr(reason, "rgb"), "rgb: cpu");
    CHECK(!strcmp(board_io_rotation_path("spi", "auto", false, &reason), "controller"), "spi: controller");
    CHECK(!strcmp(board_io_rotation_path("dsi", "controller", true, &reason), "controller") &&
              !strcmp(reason, "rotby=controller"), "a board may trust its dsi controller beside a PPA");
    CHECK(!strcmp(board_io_rotation_path("spi", "cpu", false, &reason), "cpu"), "a board may turn on the cpu");
    CHECK(!strcmp(board_io_rotation_path("dsi", "cpu", true, &reason), "cpu"), "cpu stays the CPU beside a PPA");
    CHECK(!strcmp(board_io_rotation_path("dsi", "ppa", true, &reason), "ppa") && !strcmp(reason, "rotby=ppa"), "ppa where it copies");
    CHECK(!strcmp(board_io_rotation_path("dsi", "ppa", false, &reason), "cpu") && strstr(reason, "PPA"), "ppa without a PPA copy: cpu");
    CHECK(!strcmp(board_io_rotation_path("rgb", "ppa", false, &reason), "cpu"), "ppa on another bus: cpu");
    CHECK(!strcmp(board_io_rotation_path("epd", "cpu", false, &reason), "controller") &&
              !strcmp(board_io_rotation_path("epd", "ppa", true, &reason), "controller"), "an e-paper has no cpu or ppa path");
    CHECK(board_io_rotation_valid(270) && !board_io_rotation_valid(45) && !board_io_rotation_valid(360) &&
              !board_io_rotation_valid(-90), "only the four rotations");

    board_io_orientation_t orientation = {.degrees = 180, .mount = 180, .touch = {false, false, false}};
    orientation.path = board_io_rotation_path("dsi", "auto", false, &orientation.reason);
    char line[160];
    board_io_orientation_line(line, sizeof line, &orientation);
    CHECK(!strcmp(line, "orientation: 180 degrees by cpu (auto: a dsi controller may ignore MADCTL), mounted 180, "
                        "touch as reported"), "the line: %s", line);
    orientation = (board_io_orientation_t) {.degrees = 90, .mount = 0, .touch = {true, false, true}};
    orientation.path = board_io_rotation_path("spi", "auto", false, &orientation.reason);
    board_io_orientation_line(line, sizeof line, &orientation);
    CHECK(!strcmp(line, "orientation: 90 degrees by controller (auto: the controller takes MADCTL), mounted 0, "
                        "touch swapped, mirrored y"), "the line: %s", line);
}

static void modes_are_the_paths_a_backend_takes_as_themselves(void)
{
    static const struct {
        const char *bus;
        board_io_turners_t turners;
        const char *want;
    } CASES[] = {
        {"spi", {true, true, false, false}, "auto,controller,cpu"},  {"dsi", {true, true, false, false}, "auto,controller,cpu"},
        {"dsi", {true, true, true, false}, "auto,controller,cpu,ppa"}, {"rgb", {false, true, false, false}, "auto,cpu"},
        {"epd", {true, false, false, false}, "auto,controller"},      {"epd", {true, true, false, false}, "auto,controller"},
        {"spi", {true, false, false, false}, "auto,controller"},      {"rgb", {false, false, false, false}, ""},
        {"spi", {false, false, false, false}, ""},                    {"rgb", {true, true, false, true}, "auto,controller,cpu"},
    };
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        char modes[32];
        board_io_rotation_modes(CASES[index].bus, CASES[index].turners, modes, sizeof modes);
        CHECK(!strcmp(modes, CASES[index].want), "%s offers '%s', not '%s'", CASES[index].bus, modes, CASES[index].want);
    }
    const char *reason;
    CHECK(!board_io_rotation_route("rgb", "auto", (board_io_turners_t) {false, false, false, false}, false, &reason), "no way to turn: no path");
}

/* A choice that runs as another path says why: the bus has no PPA copy, the PPA did not register, or no command channel. */
static void a_choice_that_fell_back_says_why(void)
{
    const board_io_turners_t none = {true, true, false, false};
    const char *reason, *path = board_io_rotation_route("rgb", "ppa", none, false, &reason);
    CHECK(!strcmp(path, "cpu") && !strcmp(board_io_rotation_why("rgb", "ppa", path), "bus"), "ppa on rgb: cpu, bus");
    path = board_io_rotation_route("dsi", "ppa", none, false, &reason);
    CHECK(!strcmp(path, "cpu") && !strcmp(board_io_rotation_why("dsi", "ppa", path), "ppa"), "ppa on dsi without a client: cpu, ppa");
    path = board_io_rotation_route("dsi", "ppa", (board_io_turners_t) {true, true, true, false}, false, &reason);
    CHECK(!strcmp(path, "ppa") && !board_io_rotation_why("dsi", "ppa", path), "ppa honoured says nothing");
    path = board_io_rotation_route("rgb", "controller", (board_io_turners_t) {false, true, false, false}, false, &reason);
    CHECK(!strcmp(path, "cpu") && !strcmp(board_io_rotation_why("rgb", "controller", path), "controller"), "controller with no channel");
    CHECK(!board_io_rotation_why("dsi", "auto", "ppa") && !board_io_rotation_why("dsi", "", "cpu") && !board_io_rotation_why("dsi", NULL, "cpu"),
          "auto and none are never a fall back");
}

/* An ST7701 on rgb mirrors by command at 0 and 180; a quarter turn needs a swap, so it runs on the CPU, by any wiring. */
static void a_mirroring_controller_takes_the_turns_without_a_swap(void)
{
    const board_io_turners_t st7701 = {true, true, false, true};
    for (int swapped_wiring = 0; swapped_wiring < 2; swapped_wiring++) {
        for (size_t index = 0; index < sizeof DEGREES / sizeof DEGREES[0]; index++) {
            bool swaps = board_io_flip_turned((board_io_flip_t) {swapped_wiring, true, false}, -DEGREES[index]).swap_xy;
            const char *reason = NULL, *path = board_io_rotation_route("rgb", "auto", st7701, swaps, &reason);
            const char *want = swaps ? "cpu" : "controller";
            CHECK(!strcmp(path, want), "wiring swapped %d, %d degrees: %s (%s), not %s", swapped_wiring, DEGREES[index], path, reason, want);
            path = board_io_rotation_route("rgb", "controller", st7701, swaps, &reason);
            CHECK(!strcmp(path, want) && (!swaps || strstr(reason, "swap")), "rotby=controller at %d: %s (%s)", DEGREES[index], path, reason);
        }
    }
    const char *reason = NULL;
    CHECK(!strcmp(board_io_rotation_route("rgb", "cpu", st7701, false, &reason), "cpu"), "rotby=cpu stays the CPU beside an ST7701");
    CHECK(!strcmp(board_io_rotation_route("rgb", "auto", (board_io_turners_t) {false, true, false, false}, false, &reason), "cpu") &&
              strstr(reason, "no command channel"), "an rgb panel without a command channel turns on the CPU: %s", reason);
    CHECK(!strcmp(board_io_rotation_route("spi", "auto", (board_io_turners_t) {true, true, false, false}, true, &reason), "controller"),
          "a controller that swaps keeps its quarter turns");
}

/* @req HW-93. The rectangles the Tab5 stalled on (draw_bitmap's x,y-x,y with exclusive ends) are the ones IDF v6.1 leaves unguarded. */
static void ppa_lost_end_predicate(void)
{
    CHECK(board_io_ppa_may_lose_end(548 - 541, 1246 - 4), "the first observed stall, 541,4-548,1246, is flagged");
    CHECK(board_io_ppa_may_lose_end(281 - 213, 412 - 357), "the second observed stall, 213,357-281,412, is flagged");
    CHECK(board_io_ppa_may_lose_end(349 - 279, 64), "the job lost at 279,0-349,64, a last unit equal to the FIFO, is flagged");
    CHECK(!board_io_ppa_may_lose_end(38, 1280), "the Tab5's landscape band of 38 lines is not");
    CHECK(!board_io_ppa_may_lose_end(64, 16) && !board_io_ppa_may_lose_end(1, 1), "one unit is never cut, so never flagged");
    CHECK(!board_io_ppa_may_lose_end(128, 32) && !board_io_ppa_may_lose_end(64, 48), "whole units leave a full block");
    CHECK(board_io_ppa_may_lose_end(65, 40), "a one-pixel leftover column of 65 across is flagged");
    CHECK(board_io_ppa_may_lose_end(7, 352), "the 7 px column cut from the 135x358 area, lost 73 times in 100, is flagged");
    CHECK(!board_io_ppa_may_lose_end(7, 48) && !board_io_ppa_may_lose_end(71, 352), "48 rows of it ended, and so did 71 across");
}

/* @req HW-93. The shapes a Tab5 (P4 rev 1.3, IDF v6.1.1, 90 degrees) lost, written apart from the predicate under test. */
static bool measured_lost(int width, int height)
{
    int last_rows = height % 16 ? height % 16 : 16;
    return (width == 6 || width == 7) && height > 48 && width * last_rows >= 96;
}

static bool blocks_overlap(board_io_block_t one, board_io_block_t other)
{
    return one.x < other.x + other.width && other.x < one.x + one.width && one.y < other.y + other.height && other.y < one.y + one.height;
}

/* Why one block of the width x height area is wrong on its own, or NULL. */
static const char *block_fault(board_io_block_t block, int width, int height)
{
    if (block.width < 1 || block.height < 1 || block.x < 0 || block.y < 0 || block.x + block.width > width || block.y + block.height > height) {
        return "a block is empty or leaves the area";
    }
    if (measured_lost(block.width, block.height)) {
        return "a block has a shape a Tab5 lost";
    }
    return board_io_ppa_may_lose_end(block.width, block.height) ? "a block may lose its end" : NULL;
}

/* Why the blocks do not tile the width x height area once with none that may lose its end, or NULL. */
static const char *blocks_fault(int width, int height, const board_io_block_t *blocks, int count)
{
    long covered = 0;
    for (int index = 0; index < count; index++) {
        const char *fault = block_fault(blocks[index], width, height);
        for (int other = 0; other < index && !fault; other++) {
            fault = blocks_overlap(blocks[index], blocks[other]) ? "two blocks overlap" : NULL;
        }
        if (fault) {
            return fault;
        }
        covered += (long) blocks[index].width * blocks[index].height;
    }
    return count && covered != (long) width * height ? "the blocks leave a gap" : NULL;
}

/* @req HW-93. Every landed size up to the Tab5's glass: a safe area stays one job, a flagged one is tiled once by blocks that end. */
static void blocks_tile_every_size(void)
{
    for (int width = 1; width <= 720; width++) {
        for (int height = 1; height <= 1280; height++) {
            board_io_block_t blocks[BOARD_IO_PPA_BLOCKS_MAX];
            int count = board_io_ppa_blocks(width, height, blocks);
            bool flagged = board_io_ppa_may_lose_end(width, height);
            const char *fault = count < 0 || count > BOARD_IO_PPA_BLOCKS_MAX ? "a count out of range"
                                : !flagged && (count != 1 || blocks[0].width != width || blocks[0].height != height)
                                    ? "a safe area is cut"
                                    : blocks_fault(width, height, blocks, count);
            if (fault) {
                CHECK(false, "%dx%d: %s", width, height, fault);
                return;
            }
        }
    }
    static const struct {
        int width, height, count;
    } SHAPES[] = {{720, 18, 2}, {7, 1242, 0}, {135, 358, 3}, {68, 55, 2}, {70, 64, 2}, {641, 18, 3}, {5, 40, 3}, {5, 80, 0}, {720, 1, 0}};
    for (size_t shape = 0; shape < sizeof SHAPES / sizeof SHAPES[0]; shape++) {
        board_io_block_t blocks[BOARD_IO_PPA_BLOCKS_MAX];
        int count = board_io_ppa_blocks(SHAPES[shape].width, SHAPES[shape].height, blocks);
        CHECK(count == SHAPES[shape].count, "%dx%d: %d blocks, not %d", SHAPES[shape].width, SHAPES[shape].height, count,
              SHAPES[shape].count);
    }
}

enum { MARGIN = 3, SOURCE_OFFSET = 2, SOURCE_PADDING = 3, PIXELS_MAX = 1 << 17 };   /* the largest shape's frame or source */
static uint16_t s_source[PIXELS_MAX], s_by_cpu[PIXELS_MAX], s_by_blocks[PIXELS_MAX], s_cut[PIXELS_MAX], s_turned[PIXELS_MAX];

/* The source rectangle at (x, y) cut out and turned on its own, as the PPA turns one job, into s_turned. */
static void block_turned(board_io_block_t source, int stride, int degrees)
{
    for (int row = 0; row < source.height; row++) {
        memcpy(s_cut + row * source.width, s_source + (size_t) (source.y + row) * stride + SOURCE_OFFSET + source.x,
               sizeof(uint16_t) * (size_t) source.width);
    }
    if (degrees) {
        board_io_pixels_turned(s_cut, s_turned, source.width, source.height, degrees);
    } else {
        memcpy(s_turned, s_cut, sizeof(uint16_t) * (size_t) source.width * (size_t) source.height);
    }
}

/* The CPU copy and the area's blocks, each turned on its own, write the same frame, inside the area only; true where no plan
 * covers the area, which the CPU copies. */
static bool blocks_land_as_the_cpu_copies(int width, int height, int degrees)
{
    int frame_width = width + 2 * MARGIN, frame_height = height + 2 * MARGIN;
    int source_width = degrees % 180 ? height : width, source_height = degrees % 180 ? width : height;
    int stride = SOURCE_OFFSET + source_width + SOURCE_PADDING;
    for (size_t index = 0; index < (size_t) stride * source_height; index++) {
        s_source[index] = (uint16_t) (index * 2654435761u >> 7);
    }
    size_t frame_pixels = (size_t) frame_width * frame_height;
    for (size_t index = 0; index < frame_pixels; index++) {
        s_by_cpu[index] = s_by_blocks[index] = 0xBEEF;
    }
    for (int y = 0; y < height; y++) {
        board_io_turn_row(s_by_cpu + (size_t) (MARGIN + y) * frame_width + MARGIN, s_source + SOURCE_OFFSET, stride, width, height, y, degrees);
    }
    board_io_block_t blocks[BOARD_IO_PPA_BLOCKS_MAX];
    int count = board_io_ppa_blocks(width, height, blocks);
    for (int index = 0; index < count; index++) {
        board_io_block_t landed = blocks[index], source = board_io_block_source(landed, width, height, degrees);
        if (source.width * source.height != landed.width * landed.height || (degrees % 180 && source.width != landed.height)) {
            return false;
        }
        block_turned(source, stride, degrees);
        for (int row = 0; row < landed.height; row++) {
            memcpy(s_by_blocks + (size_t) (MARGIN + landed.y + row) * frame_width + MARGIN + landed.x, s_turned + row * landed.width,
                   sizeof(uint16_t) * (size_t) landed.width);
        }
    }
    return !count || !memcmp(s_by_cpu, s_by_blocks, sizeof(uint16_t) * frame_pixels);
}

/* @req HW-93. Pixel for pixel, at every rotation: all small sizes, and the Tab5's flagged shapes and band. */
static void blocks_land_the_cpu_copy(void)
{
    static const int SHAPES[][2] = {{720, 18}, {720, 22}, {641, 18}, {7, 1242}, {135, 358}, {68, 55}, {70, 64}, {130, 17}, {68, 17}, {38, 1280}};
    for (int turn = 0; turn < 4; turn++) {
        for (int width = 1; width <= 80; width++) {
            for (int height = 1; height <= 40; height++) {
                if (!blocks_land_as_the_cpu_copies(width, height, DEGREES[turn])) {
                    CHECK(false, "%dx%d at %d: the blocks land other pixels than the CPU copy", width, height, DEGREES[turn]);
                    return;
                }
            }
        }
        for (size_t shape = 0; shape < sizeof SHAPES / sizeof SHAPES[0]; shape++) {
            CHECK(blocks_land_as_the_cpu_copies(SHAPES[shape][0], SHAPES[shape][1], DEGREES[turn]), "%dx%d at %d: other pixels",
                  SHAPES[shape][0], SHAPES[shape][1], DEGREES[turn]);
        }
    }
}

/* @req HW-93. Rows in glass order are the pixels board_io_pixels_turned() puts there, from a source with padding. */
static void rows_turn_as_the_whole_area_does(void)
{
    enum { W = 5, H = 3, PAD = 2 };
    for (int turn = 0; turn < 4; turn++) {
        int degrees = DEGREES[turn], width = degrees % 180 ? H : W, height = degrees % 180 ? W : H;
        uint16_t picture[H * W], padded[H * (W + PAD)], want[H * W], glass[W];
        for (int index = 0; index < H * W; index++) {
            picture[index] = (uint16_t) (index * 7 + 1);
        }
        for (int row = 0; row < H; row++) {
            for (int column = 0; column < W + PAD; column++) {
                padded[row * (W + PAD) + column] = column < W ? picture[row * W + column] : 0xDEAD;
            }
        }
        memcpy(want, picture, sizeof want);   /* 0 degrees leaves the target as it is */
        board_io_pixels_turned(picture, want, W, H, degrees);
        for (int y = 0; y < height; y++) {
            board_io_turn_row(glass, padded, W + PAD, width, height, y, degrees);
            CHECK(!memcmp(glass, want + y * width, sizeof(uint16_t) * (size_t) width), "row %d at %d degrees", y, degrees);
        }
    }
}

int main(void)
{
    ppa_lost_end_predicate();
    blocks_tile_every_size();
    blocks_land_the_cpu_copy();
    rows_turn_as_the_whole_area_does();
    areas_cover_the_panel_once();
    pixels_follow_their_area();
    a_tap_lands_on_what_is_drawn();
    under_glass_inverts_the_turn();
    no_key_leaves_the_touch_as_it_was();
    a_native_frame_controller_needs_swap_and_mirror_x();
    touch_keys_find_every_frame();
    reading_follows_the_oracle();
    a_full_width_row_is_reachable();
    quarter_turns_stay_rotations();
    paths_and_the_line();
    modes_are_the_paths_a_backend_takes_as_themselves();
    a_choice_that_fell_back_says_why();
    a_mirroring_controller_takes_the_turns_without_a_swap();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("ok - area, pixels, touch, path and line for every rotation\n");
    return 0;
}
