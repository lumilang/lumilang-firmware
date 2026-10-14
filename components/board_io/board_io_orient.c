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

const char *board_io_rotation_path(const char *bus, const char *choice, const char **reason)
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
    if (epd) {
        *reason = "e-paper: whole frames, no flush to turn";
        return "controller";
    }
    if (!strcmp(bus, "rgb")) {
        *reason = "auto: rgb has no command channel";
        return "cpu";
    }
    if (!strcmp(bus, "dsi")) {
        *reason = "auto: a dsi controller may ignore MADCTL";
        return "cpu";
    }
    *reason = "auto: the controller takes MADCTL";
    return "controller";
}

const char *board_io_rotation_route(const char *bus, const char *choice, bool controller_turns, bool flush_turns,
                                    const char **reason)
{
    const char *path = board_io_rotation_path(bus, choice, reason);
    if (!strcmp(path, "controller") && !controller_turns) {
        path = "cpu";
        *reason = "this backend has no controller to ask";
    }
    if (!strcmp(path, "cpu") && !flush_turns) {
        *reason = "this backend can neither ask a controller nor turn its flush";
        return NULL;
    }
    return path;
}

void board_io_rotation_modes(const char *bus, bool controller_turns, bool flush_turns, char *out, size_t size)
{
    const char *reason;
    out[0] = '\0';
    if (!board_io_rotation_route(bus, "auto", controller_turns, flush_turns, &reason)) {
        return;
    }
    snprintf(out, size, "auto");
    for (const char *const *mode = (const char *const[]) {"controller", "cpu", NULL}; *mode; mode++) {
        const char *path = board_io_rotation_route(bus, *mode, controller_turns, flush_turns, &reason);
        if (path && !strcmp(path, *mode)) {   /* a choice that falls to the other path is not a mode of its own */
            snprintf(out + strlen(out), size - strlen(out), ",%s", *mode);
        }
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
