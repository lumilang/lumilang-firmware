/* @req HW-70. Turning a picture and its touch by quarter turns; see board_io_orient.h. */
#include "board_io_orient.h"

#include <stdio.h>
#include <string.h>

bool board_io_rotation_valid(int degrees)
{
    return degrees == 0 || degrees == 90 || degrees == 180 || degrees == 270;
}

static int quarter_turns(int degrees)
{
    return ((degrees / 90) % 4 + 4) % 4;
}

board_io_flip_t board_io_flip_turned(board_io_flip_t flip, int degrees)
{
    for (int turn = quarter_turns(degrees); turn > 0; turn--) {
        /* (x, y) -> (max_y - y, x) after the triple: unswapped flips y, swapped flips x. */
        flip = flip.swap_xy ? (board_io_flip_t) {false, !flip.mirror_x, flip.mirror_y}
                            : (board_io_flip_t) {true, flip.mirror_x, !flip.mirror_y};
    }
    return flip;
}

board_io_flip_t board_io_touch_flip(board_io_flip_t wiring, board_io_flip_t flipped, int mount, int degrees)
{
    board_io_flip_t own = {wiring.swap_xy != flipped.swap_xy, wiring.mirror_x != flipped.mirror_x,
                           wiring.mirror_y != flipped.mirror_y};
    return board_io_flip_turned(own, mount - degrees);
}

bool board_io_touch_across(bool touch_swap_axes, int mount)
{
    return touch_swap_axes != (mount % 180 != 0);
}

void board_io_touch_read(board_io_flip_t wiring, board_io_flip_t flipped, int mount, int degrees, int width, int height, int *x, int *y)
{
    bool across = board_io_touch_across(wiring.swap_xy != flipped.swap_xy, mount);
    int x_max = across ? height : width, y_max = across ? width : height;
    board_io_flip_t touch = board_io_touch_flip(wiring, flipped, mount, degrees);
    int mirrored_x = touch.mirror_x ? (x_max - *x) & 0xffff : *x;   /* esp_lcd_touch's coordinates are 16 bits: past a maximum they wrap */
    int mirrored_y = touch.mirror_y ? (y_max - *y) & 0xffff : *y;
    *x = touch.swap_xy ? mirrored_y : mirrored_x;
    *y = touch.swap_xy ? mirrored_x : mirrored_y;
}

board_io_area_t board_io_area_turned(board_io_area_t area, int degrees, int width, int height)
{
    switch (quarter_turns(degrees)) {
    case 1:   /* (x, y) -> (width - 1 - y, x) */
        return (board_io_area_t) {width - 1 - area.y2, area.x1, width - 1 - area.y1, area.x2};
    case 2:
        return (board_io_area_t) {width - 1 - area.x2, height - 1 - area.y2, width - 1 - area.x1, height - 1 - area.y1};
    case 3:   /* (x, y) -> (y, height - 1 - x) */
        return (board_io_area_t) {area.y1, height - 1 - area.x2, area.y2, height - 1 - area.x1};
    default:
        return area;
    }
}

/* Reversing the pixels is #1977's turn180(). */
static void pixels_reversed(uint16_t *pixels, size_t count)
{
    for (size_t front = 0, back = count - 1; front < back; front++, back--) {
        uint16_t kept = pixels[front];
        pixels[front] = pixels[back];
        pixels[back] = kept;
    }
}

void board_io_pixels_turned(uint16_t *source, uint16_t *target, int width, int height, int degrees)
{
    int turns = quarter_turns(degrees);
    size_t count = (size_t) width * (size_t) height;
    if (turns == 2 && count && (!target || target == source)) {
        pixels_reversed(source, count);
        return;
    }
    if (turns == 2) {
        for (size_t index = 0; index < count; index++) {
            target[index] = source[count - 1 - index];
        }
        return;
    }
    if (turns != 1 && turns != 3) {
        return;
    }
    /* The landed area is height wide: a source row becomes a target column. */
    for (int row = 0; row < height; row++) {
        const uint16_t *line = source + (size_t) row * (size_t) width;
        for (int column = 0; column < width; column++) {
            size_t at = turns == 1 ? (size_t) column * (size_t) height + (size_t) (height - 1 - row)
                                   : (size_t) (width - 1 - column) * (size_t) height + (size_t) row;
            target[at] = line[column];
        }
    }
}

static const char *auto_path(const char *bus, bool ppa_copies, const char **reason)
{
    if (!strcmp(bus, "rgb")) {
        *reason = "auto: rgb has no command channel";
        return "cpu";
    }
    if (!strcmp(bus, "dsi")) {
        *reason = ppa_copies ? "auto: the PPA turns the copy" : "auto: a dsi controller may ignore MADCTL";
        return ppa_copies ? "ppa" : "cpu";
    }
    *reason = "auto: the controller takes MADCTL";
    return "controller";
}

const char *board_io_rotation_path(const char *bus, const char *choice, bool ppa_copies, const char **reason)
{
    bool epd = !strcmp(bus, "epd");
    if (choice && !strcmp(choice, "controller")) {
        *reason = "rotby=controller";
        return "controller";
    }
    if (choice && !strcmp(choice, "cpu") && !epd) {
        *reason = "rotby=cpu";
        return "cpu";
    }
    if (choice && !strcmp(choice, "ppa") && !epd) {
        *reason = ppa_copies ? "rotby=ppa" : "rotby=ppa, but nothing here copies by PPA";
        return ppa_copies ? "ppa" : "cpu";
    }
    if (epd) {
        *reason = "e-paper: whole frames, no flush to turn";
        return "controller";
    }
    return auto_path(bus, ppa_copies, reason);
}

static bool automatic(const char *choice)
{
    return !choice || !choice[0] || !strcmp(choice, "auto");
}

const char *board_io_rotation_route(const char *bus, const char *choice, board_io_turners_t turners, bool swaps,
                                    const char **reason)
{
    const char *path = board_io_rotation_path(bus, choice, turners.ppa, reason);
    if (!strcmp(path, "cpu") && !strcmp(bus, "rgb") && turners.controller && automatic(choice)) {
        path = "controller";
        *reason = "auto: the controller mirrors by command";
    }
    if (!strcmp(path, "controller") && turners.controller && turners.mirrors_only && swaps) {
        path = "cpu";
        *reason = "the controller mirrors but cannot swap axes";
    }
    if (!strcmp(path, "controller") && !turners.controller) {
        path = "cpu";
        *reason = "this backend has no controller to ask";
    }
    if (!strcmp(path, "cpu") && !turners.flush) {
        *reason = "this backend can neither ask a controller nor turn its flush";
        return NULL;
    }
    return path;
}

const char *board_io_rotation_why(const char *bus, const char *choice, const char *path)
{
    if (automatic(choice) || !strcmp(choice, path)) {
        return NULL;
    }
    return !strcmp(choice, "ppa") && !strcmp(bus, "dsi") ? "ppa" : !strcmp(choice, "controller") ? "controller" : "bus";
}

void board_io_rotation_modes(const char *bus, board_io_turners_t turners, char *out, size_t size)
{
    const char *reason;
    out[0] = '\0';
    if (!board_io_rotation_route(bus, "auto", turners, false, &reason)) {
        return;
    }
    snprintf(out, size, "auto");
    for (const char *const *mode = (const char *const[]) {"controller", "cpu", "ppa", NULL}; *mode; mode++) {
        const char *path = board_io_rotation_route(bus, *mode, turners, false, &reason);
        if (path && !strcmp(path, *mode)) {   /* a choice that falls to the other path is not a mode of its own */
            snprintf(out + strlen(out), size - strlen(out), ",%s", *mode);
        }
    }
}

void board_io_turn_row(uint16_t *glass, const uint16_t *source, int stride, int landed_width, int landed_height, int glass_y,
                       int degrees)
{
    for (int x = 0; x < landed_width; x++) {
        glass[x] = degrees == 90    ? source[(size_t) (landed_width - 1 - x) * stride + glass_y]
                   : degrees == 180 ? source[(size_t) (landed_height - 1 - glass_y) * stride + landed_width - 1 - x]
                   : degrees == 270 ? source[(size_t) x * stride + landed_height - 1 - glass_y]
                                    : source[(size_t) glass_y * stride + x];
    }
}

static const char *touch_words(board_io_flip_t flip)
{
    static const char *const WORDS[8] = {
        "as reported", "mirrored y", "mirrored x", "mirrored x and y",
        "swapped", "swapped, mirrored y", "swapped, mirrored x", "swapped, mirrored x and y",
    };
    return WORDS[(flip.swap_xy ? 4 : 0) | (flip.mirror_x ? 2 : 0) | (flip.mirror_y ? 1 : 0)];
}

int board_io_orientation_line(char *out, size_t size, const board_io_orientation_t *orientation)
{
    return snprintf(out, size, "orientation: %d degrees by %s (%s), mounted %d, touch %s", orientation->degrees,
                    orientation->path, orientation->reason, orientation->mount, touch_words(orientation->touch));
}
