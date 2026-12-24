/* @req HW-236. Two SSD1683 in cascade, as epd_ssd1683.h drives them: a model of both controllers' RAM (window, data entry
 * mode, address counter; a command with bit 7 set reaches the slave alone) is fed our stream and, separately, the stream
 * Elecrow's 5.79" factory code sends for the same picture (its EPD_Display with its 800-column canvas at Rotation 180,
 * restated here from the published code: command values and loop order). Both must leave every RAM byte equal, whether
 * a command without bit 7 reaches the slave too or the master alone. Prints nothing on success. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_ssd1683.h"

#define WIDTH 792
#define HEIGHT 272
#define VENDOR_CANVAS 800   /* the vendor's canvas: 396 columns, the 8 unseen ones, 396 columns */
#define SEAM 396

typedef struct {
    uint8_t ram[2][EPD_SSD1683_GATES][EPD_CHIP_BYTES];   /* 0x24 black/white, 0x26 red or old */
    int entry, x_start, x_end, y_start, y_end, x, y;
    int writing;   /* the RAM a data byte goes to: 0, 1, or -1 for none */
} chip_t;

typedef struct {
    chip_t chips[2];      /* master, slave */
    bool broadcast;       /* a command without bit 7 reaches the slave too */
    int command;          /* the open command, -1 none */
    uint8_t data[8];
    int length;
    int clock_out;        /* 0x21's byte B as last sent, -1 never */
    int gate_count_sent;         /* 0x01 commands seen */
    int slave_only_ram;   /* RAM writes addressed to the slave alone */
} pair_t;

static int s_failures;

static void expect(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        s_failures++;
    }
}

static void pair_reset(pair_t *pair, bool broadcast)
{
    memset(pair, 0, sizeof *pair);
    pair->broadcast = broadcast;
    pair->command = -1;
    pair->clock_out = -1;
    for (int index = 0; index < 2; index++) {
        memset(pair->chips[index].ram, 0x55, sizeof pair->chips[index].ram);   /* neither colour: an unwritten byte shows */
        pair->chips[index].writing = -1;
    }
}

/* One RAM byte at the counter, then the counter moves as the data entry mode says (datasheet, command 0x11). */
static void chip_write(chip_t *chip, uint8_t value)
{
    if (chip->x >= 0 && chip->x < EPD_CHIP_BYTES && chip->y >= 0 && chip->y < EPD_SSD1683_GATES) {
        chip->ram[chip->writing][chip->y][chip->x] = value;
    }
    int x_step = chip->entry & 1 ? 1 : -1, y_step = chip->entry & 2 ? 1 : -1;
    if (chip->entry & 4) {   /* AM: y first */
        if (chip->y == chip->y_end) {
            chip->y = chip->y_start;
            chip->x += x_step;
        } else {
            chip->y += y_step;
        }
    } else if (chip->x == chip->x_end) {
        chip->x = chip->x_start;
        chip->y += y_step;
    } else {
        chip->x += x_step;
    }
}

static void chip_command(chip_t *chip, int command, const uint8_t *data, int length)
{
    switch (command) {
    case 0x11: chip->entry = data[0]; break;
    case 0x44: chip->x_start = data[0], chip->x_end = data[1]; break;
    case 0x45: chip->y_start = data[0] | data[1] << 8, chip->y_end = data[2] | data[3] << 8; break;
    case 0x4e: chip->x = data[0]; break;
    case 0x4f: chip->y = data[0] | data[1] << 8; break;
    default: break;
    }
    (void) length;
}

static bool reaches(const pair_t *pair, int command, int chip)
{
    return command & EPD_SLAVE ? chip == 1 : chip == 0 || pair->broadcast;
}

/* The command's parameters are complete when the next command starts. */
static void pair_close(pair_t *pair)
{
    if (pair->command < 0) {
        return;
    }
    int bare = pair->command & 0x7f;
    for (int chip = 0; chip < 2; chip++) {
        if (reaches(pair, pair->command, chip)) {
            chip_command(&pair->chips[chip], bare, pair->data, pair->length);
        }
    }
    if (bare == 0x21) {
        pair->clock_out = pair->length > 1 ? pair->data[1] : 0;
    }
    pair->gate_count_sent += bare == 0x01;
    pair->command = -1;
}

static void pair_byte(pair_t *pair, uint8_t value)
{
    int bare = pair->command & 0x7f;
    if (bare == 0x24 || bare == 0x26) {
        for (int chip = 0; chip < 2; chip++) {
            if (reaches(pair, pair->command, chip)) {
                pair->chips[chip].writing = bare == 0x24 ? 0 : 1;
                chip_write(&pair->chips[chip], value);
            }
        }
    } else if (pair->length < (int) sizeof pair->data) {
        pair->data[pair->length++] = value;
    }
}

/* epd_ssd1683.h's send: cmd -1 continues the open command's data. */
static void pair_send(void *context, int command, const uint8_t *data, size_t length)
{
    pair_t *pair = context;
    if (command >= 0) {
        pair_close(pair);
        pair->command = command;
        pair->length = 0;
        pair->slave_only_ram += command == (0x24 | EPD_SLAVE) || command == (0x26 | EPD_SLAVE);
    }
    for (size_t index = 0; index < length; index++) {
        pair_byte(pair, data[index]);
    }
}

static void vendor_command(pair_t *pair, int command, const uint8_t *data, int length)
{
    pair_send(pair, command, data, (size_t) length);
}

/* Elecrow's canvas at Rotation 180, the one every example and its factory code use (EPD.h, Paint_SetPixel): a column at or
 * past the seam moves 8 to the right, then the point turns about the 800x272 canvas; the canvas starts white. */
static void vendor_canvas(const uint8_t *frame, uint8_t *canvas)
{
    memset(canvas, 0xff, VENDOR_CANVAS / 8 * HEIGHT);
    for (int y = 0; y < HEIGHT; y++) {
        for (int x = 0; x < WIDTH; x++) {
            int column = VENDOR_CANVAS - 1 - (x >= SEAM ? x + 8 : x), line = HEIGHT - 1 - y;
            if (!(frame[y * (WIDTH / 8) + x / 8] & (0x80 >> (x % 8)))) {
                canvas[line * (VENDOR_CANVAS / 8) + column / 8] &= (uint8_t) ~(0x80 >> (column % 8));
            }
        }
    }
}

/* One chip's 50 canvas byte columns, each from the top row down, from `*column` on. */
static void vendor_columns(pair_t *pair, const uint8_t *canvas, int *column)
{
    for (int count = 0; count < EPD_CHIP_BYTES; count++, (*column)++) {
        for (int line = 0; line < HEIGHT; line++) {
            pair_byte(pair, canvas[line * (VENDOR_CANVAS / 8) + *column]);
        }
    }
}

/* EPD_Display: master window and counter, 0x24 down each canvas byte column, then the slave's and 0xA4 for the rest. */
static void vendor_display(pair_t *pair, const uint8_t *canvas, int ram)
{
    vendor_command(pair, 0x11, (const uint8_t[]) {0x05}, 1);
    vendor_command(pair, 0x44, (const uint8_t[]) {0x00, 0x31}, 2);
    vendor_command(pair, 0x45, (const uint8_t[]) {0x0f, 0x01, 0x00, 0x00}, 4);
    vendor_command(pair, 0x4e, (const uint8_t[]) {0x00}, 1);
    vendor_command(pair, 0x4f, (const uint8_t[]) {0x0f, 0x01}, 2);
    vendor_command(pair, ram, NULL, 0);
    int column = 0;
    vendor_columns(pair, canvas, &column);
    vendor_command(pair, 0x91, (const uint8_t[]) {0x04}, 1);
    vendor_command(pair, 0xc4, (const uint8_t[]) {0x31, 0x00}, 2);
    vendor_command(pair, 0xc5, (const uint8_t[]) {0x0f, 0x01, 0x00, 0x00}, 4);
    vendor_command(pair, 0xce, (const uint8_t[]) {0x31}, 1);
    vendor_command(pair, 0xcf, (const uint8_t[]) {0x0f, 0x01}, 2);
    vendor_command(pair, ram | EPD_SLAVE, NULL, 0);
    vendor_columns(pair, canvas, &column);   /* the slave's go on from the master's last canvas column */
    pair_close(pair);
}

static uint8_t *random_frame(unsigned seed)
{
    uint8_t *frame = malloc(WIDTH / 8 * HEIGHT);
    for (int index = 0; index < WIDTH / 8 * HEIGHT; index++) {
        seed = seed * 1103515245u + 12345u;
        frame[index] = (uint8_t) (seed >> 16);
    }
    return frame;
}

static bool same_ram(const pair_t *ours, const pair_t *theirs, int ram)
{
    for (int chip = 0; chip < 2; chip++) {
        for (int y = 0; y < HEIGHT; y++) {
            if (memcmp(ours->chips[chip].ram[ram][y], theirs->chips[chip].ram[ram][y], EPD_CHIP_BYTES)) {
                fprintf(stderr, "chip %d RAM %d row %d differs\n", chip, ram, y);
                return false;
            }
        }
    }
    return true;
}

static epd_ssd1683_t sequence(pair_t *pair, uint8_t *rows, int width)
{
    return (epd_ssd1683_t) {.send = pair_send, .ctx = pair, .width = width, .height = HEIGHT, .partials = -1, .cascade = true,
                            .rows = rows};
}

/* A full frame, then a partial: our RAM equals the vendor's for the same pictures, under either reach of a plain command. */
static void check_against_vendor(bool broadcast)
{
    static pair_t ours, theirs;
    static uint8_t canvas[VENDOR_CANVAS / 8 * HEIGHT], rows[EPD_CASCADE_BATCH_ROWS * EPD_CHIP_BYTES];
    uint8_t *first = random_frame(1), *second = random_frame(2);
    pair_reset(&ours, broadcast);
    pair_reset(&theirs, broadcast);
    epd_ssd1683_t stream = sequence(&ours, rows, WIDTH);
    epd_ssd1683_init(&stream);
    expect(epd_ssd1683_frame(&stream, first, NULL), "the first frame is full");
    pair_close(&ours);
    vendor_canvas(first, canvas);
    vendor_display(&theirs, canvas, 0x24);
    vendor_display(&theirs, canvas, 0x26);
    expect(same_ram(&ours, &theirs, 0) && same_ram(&ours, &theirs, 1), "a full frame fills both RAMs of both chips as the vendor's code does");
    expect(ours.gate_count_sent == 0, "a cascade keeps the gate count's reset value: no 0x01");
    expect(ours.clock_out == EPD_CASCADE_CLOCK, "a full refresh sets 0x21 byte B's cascade bit");
    expect(ours.slave_only_ram == 2, "each RAM reaches the slave by its own command");

    expect(!epd_ssd1683_frame(&stream, second, first), "the next frame is partial");
    pair_close(&ours);
    vendor_canvas(first, canvas);
    vendor_display(&theirs, canvas, 0x26);
    vendor_canvas(second, canvas);
    vendor_display(&theirs, canvas, 0x24);
    expect(same_ram(&ours, &theirs, 0) && same_ram(&ours, &theirs, 1), "a partial puts the old frame in 0x26 and the new in 0x24 of both chips");
    expect(ours.clock_out == EPD_CASCADE_CLOCK, "a partial refresh sets the cascade bit too");
    free(first);
    free(second);
}

/* Every frame column lands once and the unseen sources are white, at every width a cascade takes. */
static void check_columns(int width)
{
    static pair_t pair;
    static uint8_t rows[EPD_CASCADE_BATCH_ROWS * EPD_CHIP_BYTES];
    uint8_t *frame = calloc((size_t) width / 8, HEIGHT);   /* all black */
    pair_reset(&pair, false);
    epd_ssd1683_t stream = sequence(&pair, rows, width);
    epd_ssd1683_frame(&stream, frame, NULL);
    pair_close(&pair);
    int white = 0, black = 0;
    for (int chip = 0; chip < 2; chip++) {
        for (int x = 0; x < EPD_CHIP_BYTES; x++) {
            uint8_t value = pair.chips[chip].ram[0][0][x];
            for (int bit = 0; bit < 8; bit++) {
                value & (0x80 >> bit) ? white++ : black++;
            }
        }
    }
    char what[96];
    snprintf(what, sizeof what, "%d wide: %d black columns, %d unseen white ones", width, black, white);
    expect(black == width && white == 2 * EPD_SSD1683_SOURCES - width, what);
    free(frame);
}

/* The non-RAM commands of a full cascade frame, byte for byte, against values recorded from the references (facts only):
 * Elecrow CrowPanel-ESP32-5.79 example/arduino/Examples/5.79_Global_refresh/EPD_Init.cpp @4a33ac0 (no licence file):
 * EPD_SetRAMMP/MA/SP/SA windows and counters, 0x22 0xF7 (EPD_Update); GxEPD2 src/gdey/GxEPD2_579_GDEY0579T93.cpp @de82887
 * (GPL-3.0): 0x21 {0x40, 0x10} (_Update_Full), 0x18 0x80. Entry modes are ours (0x01 and 0x00, Elecrow's 0x05 and 0x04 scan
 * the other way round): the RAM checks above prove the same bytes land. -1 ends the table. */
static const int CASCADE_REFERENCE[][6] = {
    {0x3c, 1, 0x01}, {0x18, 1, 0x80},   /* border ours (Elecrow 0x03, GxEPD2 none: the border only); internal sensor as both */
    {0x11, 1, 0x01}, {0x44, 2, 0x00, 0x31}, {0x45, 4, 0x0f, 0x01, 0x00, 0x00},   /* master: x 0..49, y 271..0 */
    {0x91, 1, 0x00}, {0xc4, 2, 0x31, 0x00}, {0xc5, 4, 0x0f, 0x01, 0x00, 0x00},   /* slave: x 49..0, y 271..0 */
    {0x4e, 1, 0x00}, {0x4f, 2, 0x0f, 0x01}, {0x24, 0}, {0xce, 1, 0x31}, {0xcf, 2, 0x0f, 0x01}, {0xa4, 0},
    {0x4e, 1, 0x00}, {0x4f, 2, 0x0f, 0x01}, {0x26, 0}, {0xce, 1, 0x31}, {0xcf, 2, 0x0f, 0x01}, {0xa6, 0},
    {0x21, 2, 0x40, 0x10}, {0x22, 1, 0xf7}, {0x20, 0}, {-1},
};

static int s_reference_index;
static bool s_reference_ok;

static void reference_send(void *context, int command, const uint8_t *data, size_t length)
{
    (void) context;
    if (command < 0) {
        return;   /* RAM data */
    }
    const int *row = CASCADE_REFERENCE[s_reference_index];
    bool ram = (command & 0x7f) == 0x24 || (command & 0x7f) == 0x26;
    bool same = row[0] == command && (ram || (size_t) row[1] == length);
    for (size_t index = 0; same && !ram && index < length; index++) {
        same = row[2 + index] == data[index];
    }
    if (!same && s_reference_ok) {
        fprintf(stderr, "cascade command %d (0x%02x) differs from the reference\n", s_reference_index, (unsigned) command);
    }
    s_reference_ok = s_reference_ok && same;
    s_reference_index += row[0] >= 0;
}

static void check_reference_commands(void)
{
    static uint8_t rows[EPD_CASCADE_BATCH_ROWS * EPD_CHIP_BYTES];
    uint8_t *frame = random_frame(3);
    epd_ssd1683_t stream = {.send = reference_send, .width = WIDTH, .height = HEIGHT, .partials = -1, .cascade = true, .rows = rows};
    s_reference_index = 0;
    s_reference_ok = true;
    epd_ssd1683_init(&stream);
    epd_ssd1683_frame(&stream, frame, NULL);
    expect(s_reference_ok && CASCADE_REFERENCE[s_reference_index][0] == -1, "the cascade's commands equal the references' byte for byte");
    free(frame);
}

int main(void)
{
    check_reference_commands();
    check_against_vendor(true);
    check_against_vendor(false);
    for (int width = EPD_SSD1683_SOURCES + 8; width <= 2 * EPD_SSD1683_SOURCES; width += 8) {
        check_columns(width);
    }
    return s_failures ? 1 : 0;
}
