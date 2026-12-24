/* @req HW-251. Colour e-paper that takes a 4 bpp frame: Spectra 6 (the ED2208 and T133A01 command sets) and ACeP seven-colour
 * (UC8159/SPD1656, and Waveshare's 7.3F on the ED2208 set). The command stream is portable so test_board_io_epd_colour.c checks it on
 * the host; epd_panel.c sends it over esp_lcd and waits on BUSY_N; epd_colour.c holds each vendor's init and the board rows. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A frame's nibble is one of these inks, two pixels a byte, the left one in the high nibble; the profile maps it to the controller's code. */
typedef enum {
    EPD_COLOUR_BLACK,
    EPD_COLOUR_WHITE,
    EPD_COLOUR_YELLOW,
    EPD_COLOUR_RED,
    EPD_COLOUR_BLUE,
    EPD_COLOUR_GREEN,
    EPD_COLOUR_ORANGE,
    EPD_COLOUR_INKS
} epd_colour_ink_t;

#define EPD_COLOUR_NO_INK 0xff              /* a code: the glass has no such ink */
#define EPD_COLOUR_STEP_MASTER 0x80         /* in a step's length byte: the first controller alone */
#define EPD_COLOUR_STEP_END 0xff            /* a step list's end: no controller here has a command 0xFF */

/* Or'ed into a command for the send function: which controller of two gets it; neither means both, or the only one. */
#define EPD_COLOUR_WAIT 0x100
#define EPD_COLOUR_TO_MASTER 0x200
#define EPD_COLOUR_TO_SLAVE 0x400

#define EPD_COLOUR_POWER_ON 0x04
#define EPD_COLOUR_POWER_OFF 0x02
#define EPD_COLOUR_DEEP_SLEEP 0x07
#define EPD_COLOUR_DATA_START 0x10
#define EPD_COLOUR_REFRESH 0x12
#define EPD_COLOUR_DEEP_SLEEP_CHECK 0xa5

typedef struct {
    const char    *name;              /* the vendor table, as the log says it */
    const uint8_t *init;              /* steps: command, length (| STEP_MASTER), parameters; STEP_END ends */
    const uint8_t *before_data;       /* the same form, before each frame's data; NULL none */
    const uint8_t *after_power_on;    /* the same form, after PON's wait and before DRF; NULL none */
    uint8_t        codes[EPD_COLOUR_INKS];
    uint16_t       width, height;     /* the glass the init's TRES is written for */
    uint8_t        clock_mhz;         /* the vendor's SPI write clock */
    bool           dual;              /* two controllers: the first takes the left half of every row */
    bool           bare;              /* DRF and POF go without their 0x00 parameter (UC8159) */
} epd_colour_profile_t;

/* The family `controller` names ("ED2208", "T133A01", "UC8159", "SPD1656"), else NULL; `board`'s row picks its vendor's table
 * within it and, for two controllers, the second chip select (-1 none). A two-controller family with no row is refused: the
 * second chip select is a board fact. */
const epd_colour_profile_t *epd_colour_profile(const char *board, const char *controller, int *second_cs);
bool epd_colour_named(const char *controller);
/* The SPI clock for this board: at most its colour profile's vendor clock, `fallback` when it has none. */
int epd_colour_clock_hz(const char *board, const char *controller, int fallback);

typedef void (*epd_colour_send_t)(void *ctx, int command, const uint8_t *data, size_t length);

typedef struct {
    epd_colour_send_t          send;
    void                       *ctx;
    const epd_colour_profile_t *profile;
    int                         width, height;
    bool                        mirror_x, mirror_y;
    uint8_t                     byte_codes[256];   /* a frame byte to the controller's byte; built by epd_colour_bind */
} epd_colour_t;

/* The controller's code for a nibble: an ink the glass lacks, or no ink at all, goes as white. */
static inline uint8_t epd_colour_code(const epd_colour_profile_t *profile, int nibble)
{
    uint8_t code = nibble < EPD_COLOUR_INKS ? profile->codes[nibble] : EPD_COLOUR_NO_INK;
    return code == EPD_COLOUR_NO_INK ? profile->codes[EPD_COLOUR_WHITE] : code;
}

static inline void epd_colour_bind(epd_colour_t *panel)
{
    for (int value = 0; value < 256; value++) {
        panel->byte_codes[value] = (uint8_t) (epd_colour_code(panel->profile, value >> 4) << 4 | epd_colour_code(panel->profile, value & 0x0f));
    }
}

static inline void epd_colour_steps(const epd_colour_t *panel, const uint8_t *steps)
{
    while (steps && steps[0] != EPD_COLOUR_STEP_END) {
        int length = steps[1] & ~EPD_COLOUR_STEP_MASTER;
        int target = panel->profile->dual && (steps[1] & EPD_COLOUR_STEP_MASTER) ? EPD_COLOUR_TO_MASTER : 0;
        panel->send(panel->ctx, steps[0] | target, steps + 2, (size_t) length);
        steps += 2 + length;
    }
}

/* After a hardware reset; the panel powers on per frame. */
static inline void epd_colour_init(const epd_colour_t *panel)
{
    epd_colour_steps(panel, panel->profile->init);
}

/* `count` frame bytes from `source` into `out` as the controller takes them; mirrored, the bytes run backwards with their nibbles swapped. */
static inline void epd_colour_codes(const epd_colour_t *panel, const uint8_t *source, size_t count, uint8_t *out)
{
    for (size_t byte_index = 0; byte_index < count; byte_index++) {
        uint8_t value = panel->mirror_x ? source[count - 1 - byte_index] : source[byte_index];
        value = panel->mirror_x ? (uint8_t) (value << 4 | value >> 4) : value;
        out[byte_index] = panel->byte_codes[value];
    }
}

/* One controller's columns of every row: DTM, then a data phase per row through `row` (width / 2 bytes, DMA-capable). */
static inline void epd_colour_plane(const epd_colour_t *panel, int target, const uint8_t *frame, uint8_t *row)
{
    size_t stride = (size_t) panel->width / 2, half = panel->profile->dual ? stride / 2 : stride;
    size_t start = target == EPD_COLOUR_TO_SLAVE ? half : 0;
    panel->send(panel->ctx, EPD_COLOUR_DATA_START | target, NULL, 0);
    for (int line = 0; line < panel->height; line++) {
        int source_line = panel->mirror_y ? panel->height - 1 - line : line;
        epd_colour_codes(panel, frame + (size_t) source_line * stride, stride, row);
        panel->send(panel->ctx, -1, row + start, half);
    }
}

static inline void epd_colour_refresh_command(const epd_colour_t *panel, int command)
{
    static const uint8_t zero = 0x00;
    panel->send(panel->ctx, command, panel->profile->bare ? NULL : &zero, panel->profile->bare ? 0 : 1);
}

/* A whole frame of inks, rows top to bottom; ends with DRF: arm the BUSY_N wait before calling, POF follows it (epd_colour_rest). */
static inline void epd_colour_frame(const epd_colour_t *panel, const uint8_t *frame, uint8_t *row)
{
    epd_colour_steps(panel, panel->profile->before_data);
    if (panel->profile->dual) {
        epd_colour_plane(panel, EPD_COLOUR_TO_MASTER, frame, row);
        epd_colour_plane(panel, EPD_COLOUR_TO_SLAVE, frame, row);
    } else {
        epd_colour_plane(panel, 0, frame, row);
    }
    panel->send(panel->ctx, EPD_COLOUR_POWER_ON, NULL, 0);
    panel->send(panel->ctx, EPD_COLOUR_WAIT, NULL, 0);
    epd_colour_steps(panel, panel->profile->after_power_on);
    epd_colour_refresh_command(panel, EPD_COLOUR_REFRESH);
}

/* Once BUSY_N is high again: the drivers off. Registers and RAM survive POF. */
static inline void epd_colour_rest(const epd_colour_t *panel)
{
    epd_colour_refresh_command(panel, EPD_COLOUR_POWER_OFF);
}

/* Deep sleep: waking needs a hardware reset and init. */
static inline void epd_colour_sleep(const epd_colour_t *panel)
{
    epd_colour_refresh_command(panel, EPD_COLOUR_POWER_OFF);
    panel->send(panel->ctx, EPD_COLOUR_WAIT, NULL, 0);
    panel->send(panel->ctx, EPD_COLOUR_DEEP_SLEEP, (const uint8_t[]) {EPD_COLOUR_DEEP_SLEEP_CHECK}, 1);
}
