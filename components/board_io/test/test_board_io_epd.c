/* @req HW-97 @req HW-23 @req HW-46 @req HW-133 @req HW-207 @req HW-228 @req HW-241. epd_panel.c as the panel drives it, on a fake
 * io, clock, timer and BUSY pin: the trace of every command with its bytes, GPIO write and settle time. epd.trace beside it is
 * that trace before the driver moved into board_io; the refresh cadence, the BUSY polarity and the BUSY cap are asserted here,
 * and, printing nothing, the bring-up check's verdicts on live, silent, unpowered and stuck panels. An IT8951 runs against a
 * model that keeps the image its packets load. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_check.h"
#include "epd_it8951.h"
#include "epd_jd79676.h"
#include "epd_panel.h"
#include "epd_ssd1683.h"
#include "epd_ssd2677.h"
#include "epd_stub.h"
#include "epd_uc8179.h"
#include "esp_lcd_panel_interface.h"
#include "esp_task_wdt.h"

#define BUSY_PIN 6
#define RESET_PIN 5
#define SSD1683_REFRESH_MS 2000
#define UC8179_REFRESH_MS 3500
#define IT8951_GREYS_MS 450
#define IT8951_DIRECT_MS 260
#define SSD2677_REFRESH_MS 3000
#define SSD2677_TEMPERATURE 24
#define JD79676_REFRESH_MS 25000   /* GDEY0213F51's full refresh at 25 C */

static int s_failures;
static epd_controller_t s_controller;
static int s_chip_id;   /* what an EPD_SSD1677 row's controller answers to 0x70 */
static board_io_ssd1677_part_t s_part;   /* what the board names, in the bring-up checks */
static int s_reads;      /* reads the driver made of the controller */
static int s_waveform;   /* the last byte sent with 0xe6, the SSD2677's waveform */
static int s_done_count;
static unsigned s_done_ms;
static bool s_stuck;   /* BUSY never falls: the commands no longer re-arm it */
static bool s_quiet;   /* the bring-up checks: the golden trace is the runs above only */
static char s_open_line[96];
static unsigned s_open_bytes, s_open_hash;

static void expect(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        s_failures++;
    }
}

static void flush_line(void)
{
    if (s_open_line[0] && !s_quiet) {
        printf("%s bytes=%u fnv=%08x\n", s_open_line, s_open_bytes, s_open_hash);
    }
    s_open_line[0] = '\0';
}

static unsigned hash_bytes(unsigned hash, const uint8_t *data, size_t length)
{
    for (size_t index = 0; data && index < length; index++) {
        hash = (hash ^ data[index]) * 16777619u;
    }
    return hash;
}

static void it_model_tx(int preamble, const uint8_t *data, size_t length);

/* The level BUSY reads while the controller under test works. */
static int busy_level(void)
{
    return s_controller == EPD_SSD1683 || (s_controller == EPD_SSD1677 && !epd_is_ssd2677(s_chip_id));
}

static bool is_ssd2677_now(void)
{
    return s_controller == EPD_SSD1677 && epd_is_ssd2677(s_chip_id);
}

static int on_rx(int command)
{
    flush_line();
    s_reads++;
    int answer = command == 0x70 ? s_chip_id : command == -1 ? SSD2677_TEMPERATURE : 0;
    if (!s_quiet) {
        printf("t=%u rx 0x%02x -> 0x%02x\n", epd_stub_now_ms, command & 0xff, answer);
    }
    return answer;
}

/* How long an SSD2677 holds BUSY_N low after `command`; 0 for a command it does not wait on. */
static unsigned ssd2677_settle_ms(int command)
{
    switch (command) {
    case 0x12: return SSD2677_REFRESH_MS;
    case 0x02: return 150;
    case 0x04: return 40;
    case 0x00: case 0x40: case 0xa5: return 5;
    default: return 0;
    }
}

/* The settle times are the datasheets' orders of magnitude; the driver only has to wait on the level. */
static void arm_busy(int command)
{
    if (busy_level() && (command == 0x12 || command == 0x20)) {
        epd_stub_busy(BUSY_PIN, 1, epd_stub_now_ms + (command == 0x12 ? 10 : SSD1683_REFRESH_MS));
    } else if (is_ssd2677_now() && ssd2677_settle_ms(command)) {
        epd_stub_busy(BUSY_PIN, 0, epd_stub_now_ms + ssd2677_settle_ms(command));
    } else if ((s_controller == EPD_UC8179 || s_controller == EPD_JD79676) && (command == 0x04 || command == 0x12 || command == 0x02)) {
        unsigned refresh_ms = s_controller == EPD_JD79676 ? JD79676_REFRESH_MS : UC8179_REFRESH_MS;
        epd_stub_busy(BUSY_PIN, 0, epd_stub_now_ms + (command == 0x04 ? 40 : command == 0x12 ? refresh_ms : 150));
    }
}

static void on_tx(int command, const uint8_t *data, size_t length)
{
    if (command >= 0) {
        flush_line();
        snprintf(s_open_line, sizeof s_open_line, "t=%u tx 0x%02x", epd_stub_now_ms, command);
        s_open_bytes = 0;
        s_open_hash = 2166136261u;
    }
    if (command == 0xe6 && length == 1) {
        s_waveform = data[0];
    }
    s_open_bytes += (unsigned) length;
    s_open_hash = hash_bytes(s_open_hash, data, length);
    if (s_controller == EPD_IT8951) {
        it_model_tx(command, data, length);
        return;
    }
    if (!s_stuck) {
        arm_busy(command);
    }
}

static void on_gpio(int pin, int level)
{
    flush_line();
    if (!s_quiet) {
        printf("t=%u gpio %d=%d\n", epd_stub_now_ms, pin, level);
    }
}

static void on_done(void *context)
{
    (void) context;
    flush_line();
    if (!s_quiet) {
        printf("t=%u done\n", epd_stub_now_ms);
    }
    s_done_count++;
    s_done_ms = epd_stub_now_ms;
}

/* 1 = white, rows top to bottom; a black square at (square_x, square_y) of 40 by 40 pixels. */
static uint8_t *make_frame(int width, int height, int square_x, int square_y)
{
    uint8_t *frame = malloc((size_t) width / 8 * (size_t) height);
    memset(frame, 0xff, (size_t) width / 8 * (size_t) height);
    for (int row = square_y; row < square_y + 40; row++) {
        for (int column = square_x; column < square_x + 40; column++) {
            frame[row * (width / 8) + column / 8] &= (uint8_t) ~(0x80 >> (column % 8));
        }
    }
    return frame;
}

static void draw(esp_lcd_panel_handle_t panel, const void *frame, int width, int height, unsigned wait_ms, const char *label)
{
    flush_line();
    if (!s_quiet) {
        printf("-- %s\n", label);
    }
    int before = s_done_count;
    panel->draw_bitmap(panel, 0, 0, width, height, frame);
    esp_task_wdt_reset();   /* the display loop's next pass */
    epd_stub_advance(wait_ms);
    flush_line();
    expect(s_done_count == before + 1, label);
    expect(!epd_panel_busy(panel), "BUSY has fallen when the frame is handed back");
}


/* @req HW-241. A model of an IT8951: what its packets set, the image they load, the reads it answers. */
static struct {
    int width, height;
    uint32_t address, lisar;
    uint16_t command, arguments[8];
    int argument_count;
    bool loading, ignores_voltage, silent, stuck;
    int load_x, load_y, load_width, load_height;
    size_t loaded;
    uint8_t *image;          /* one nibble a pixel, a byte each */
    int voltage, voltage_reads, voltage_writes, voltage_read_before_write;
    unsigned refresh_until_ms;
    int refreshes, last_mode, last_area[4], packed;
} s_it;

static int arguments_needed(uint16_t command)
{
    return command == IT_COMMAND_WRITE_REGISTER ? 2 : command == IT_COMMAND_READ_REGISTER ? 1 : command == IT_COMMAND_LOAD_AREA ? 5 : command == IT_COMMAND_DISPLAY_AREA ? 5
         : command == IT_COMMAND_VOLTAGE ? (s_it.argument_count && s_it.arguments[0] == IT_VOLTAGE_SET ? 2 : 1) : 0;
}

static void it_model_write_register(const uint16_t *argument)
{
    if (argument[0] == IT_REGISTER_IMAGE_ADDRESS) {
        s_it.lisar = (s_it.lisar & 0xffff0000u) | argument[1];
    } else if (argument[0] == IT_REGISTER_IMAGE_ADDRESS + 2) {
        s_it.lisar = (s_it.lisar & 0xffffu) | (uint32_t) argument[1] << 16;
    } else if (argument[0] == IT_REGISTER_PACKING) {
        s_it.packed = argument[1];
    }
}

static void it_model_refresh(const uint16_t *argument)
{
    expect(!s_it.loading, "the refresh follows LD_IMG_END");
    for (int index = 0; index < 4; index++) {
        s_it.last_area[index] = argument[index];
    }
    s_it.last_mode = argument[4];
    s_it.refreshes++;
    s_it.refresh_until_ms = s_it.stuck ? 0xffffffffu : epd_stub_now_ms + (argument[4] == IT_MODE_GREYS ? IT8951_GREYS_MS : IT8951_DIRECT_MS);
}

static void it_model_apply(void)
{
    uint16_t *argument = s_it.arguments;
    if (s_it.command == IT_COMMAND_WRITE_REGISTER) {
        it_model_write_register(argument);
    } else if (s_it.command == IT_COMMAND_LOAD_AREA) {
        expect(argument[0] == 0x0120 && s_it.lisar == s_it.address && s_it.packed == 1, "a 4 bpp load into the image buffer, packed");
        s_it.load_x = argument[1], s_it.load_y = argument[2], s_it.load_width = argument[3], s_it.load_height = argument[4];
        expect(s_it.load_x + s_it.load_width <= s_it.width && s_it.load_y + s_it.load_height <= s_it.height, "the load stays on the glass");
        s_it.loading = true;
        s_it.loaded = 0;
    } else if (s_it.command == IT_COMMAND_DISPLAY_AREA) {
        it_model_refresh(argument);
    } else if (s_it.command == IT_COMMAND_VOLTAGE && argument[0] == IT_VOLTAGE_SET) {
        s_it.voltage_writes++;
        s_it.voltage_read_before_write = s_it.voltage_reads > 0;
        s_it.voltage = s_it.ignores_voltage ? s_it.voltage : argument[1];
    }
}

static void it_model_tx(int preamble, const uint8_t *data, size_t length)
{
    if (preamble == IT_PREAMBLE_COMMAND) {
        expect(length == 2, "a command packet carries one word");
        s_it.command = (uint16_t) (data[0] << 8 | data[1]);
        s_it.argument_count = 0;
        if (s_it.command == IT_COMMAND_LOAD_END) {
            expect(s_it.loading && s_it.loaded == (size_t) s_it.load_width * s_it.load_height, "LD_IMG_END after every pixel of the area");
            s_it.loading = false;
        }
        return;
    }
    expect(preamble == IT_PREAMBLE_WRITE && length % 2 == 0, "a write packet of whole words");
    for (size_t index = 0; index < length; index++) {
        if (s_it.loading && s_it.argument_count == 5) {
            for (int nibble = 0; nibble < 2; nibble++, s_it.loaded++) {
                int x = s_it.load_x + (int) (s_it.loaded % (size_t) s_it.load_width), y = s_it.load_y + (int) (s_it.loaded / (size_t) s_it.load_width);
                s_it.image[(size_t) y * s_it.width + x] = (uint8_t) (data[index] >> (4 - 4 * nibble) & 0xf);   /* big endian: high nibble first */
            }
        } else if (index % 2 == 1 && s_it.argument_count < 8) {
            s_it.arguments[s_it.argument_count++] = (uint16_t) (data[index - 1] << 8 | data[index]);
            if (s_it.argument_count == arguments_needed(s_it.command)) {
                it_model_apply();
            }
        }
    }
}

static void put_word(uint8_t *data, size_t length, int word, uint16_t value)
{
    if ((size_t) (2 + 2 * word + 1) < length) {
        data[2 + 2 * word] = (uint8_t) (value >> 8);
        data[3 + 2 * word] = (uint8_t) value;
    }
}

static void it_model_rx(int command, uint8_t *data, size_t length)
{
    expect(command == IT_PREAMBLE_READ, "a read packet opens with 0x1000");
    if (s_it.silent) {
        memset(data, 0xff, length);   /* nothing drives MISO; the pull-up reads ones */
        return;
    }
    if (s_it.command == IT_COMMAND_DEVICE_INFO) {
        static const char firmware[] = "SWv_0.1.0       ", lut[] = "M841_TFA2812    ";
        put_word(data, length, 0, (uint16_t) s_it.width);
        put_word(data, length, 1, (uint16_t) s_it.height);
        put_word(data, length, 2, (uint16_t) s_it.address);
        put_word(data, length, 3, (uint16_t) (s_it.address >> 16));
        for (int word = 0; word < 8; word++) {
            put_word(data, length, 4 + word, (uint16_t) (firmware[2 * word] | firmware[2 * word + 1] << 8));
            put_word(data, length, 12 + word, (uint16_t) (lut[2 * word] | lut[2 * word + 1] << 8));
        }
    } else if (s_it.command == IT_COMMAND_READ_REGISTER && s_it.arguments[0] == IT_REGISTER_REFRESHING) {
        put_word(data, length, 0, epd_stub_now_ms < s_it.refresh_until_ms ? 1 : 0);
    } else if (s_it.command == IT_COMMAND_VOLTAGE) {
        s_it.voltage_reads++;
        put_word(data, length, 0, (uint16_t) s_it.voltage);
    }
}

/* Every read once the IT8951 run arms it: the IT8951 model's packets, else on_rx's byte. */
static void on_read(int command, uint8_t *data, size_t length)
{
    if (s_controller != EPD_IT8951) {
        memset(data, on_rx(command), length);
        return;
    }
    flush_line();
    if (!s_quiet) {
        printf("t=%u rx 0x%04x bytes=%u\n", epd_stub_now_ms, (unsigned) command, (unsigned) length);
    }
    it_model_rx(command, data, length);
}

static void it_model_reset(int width, int height, int voltage)
{
    free(s_it.image);
    s_it = (typeof(s_it)) {.width = width, .height = height, .address = 0x001236e0, .voltage = voltage};
    s_it.image = calloc((size_t) width * (size_t) height, 1);
}

/* The model's image holds `frame` at every pixel, white 0xf and black 0, mirrored as asked. */
static bool it_model_shows(const uint8_t *frame, bool mirror_x, bool mirror_y)
{
    for (int y = 0; y < s_it.height; y++) {
        for (int x = 0; x < s_it.width; x++) {
            int white = frame[(size_t) y * (size_t) (s_it.width / 8) + (size_t) (x / 8)] >> (7 - x % 8) & 1;
            int shown_x = mirror_x ? s_it.width - 1 - x : x, shown_y = mirror_y ? s_it.height - 1 - y : y;
            if (s_it.image[(size_t) shown_y * (size_t) s_it.width + (size_t) shown_x] != (white ? 0xf : 0)) {
                return false;
            }
        }
    }
    return true;
}

static esp_lcd_panel_handle_t it_panel(int width, int height, int voltage_millivolts)
{
    s_controller = EPD_IT8951;
    epd_stub_busy(BUSY_PIN, 0, 0);   /* HRDY high: ready */
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t config = {.controller = EPD_IT8951, .rst = RESET_PIN, .busy = BUSY_PIN, .width = width, .height = height,
                                 .voltage_millivolts = voltage_millivolts};
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_OK, "epd_panel_new for the IT8951");
    epd_panel_on_done(panel, on_done, NULL);
    panel->reset(panel);
    panel->init(panel);
    flush_line();
    return panel;
}

/* @req HW-241. Bring-up, full and partial refreshes, an unchanged frame, mirroring, sleep and wake, and a refresh that never ends. */
static void run_it8951(int width, int height)
{
    printf("== it8951 %dx%d\n", width, height);
    it_model_reset(width, height, 1400);
    esp_lcd_panel_handle_t panel = it_panel(width, height, 0);
    expect(s_it.voltage_reads == 1 && s_it.voltage_writes == 0, "VCOM read and kept when none is asked");
    uint8_t *first = make_frame(width, height, 8, 8), *second = make_frame(width, height, 16, 0);
    draw(panel, first, width, height, 1000, "first frame: GC16 over the glass");
    expect(s_it.last_mode == IT_MODE_GREYS && s_it.last_area[2] == width && s_it.last_area[3] == height && it_model_shows(first, false, false),
           "the first frame is GC16 over the whole glass and the image holds it");
    epd_check_t check;
    epd_panel_check(panel, &check);
    expect(!strcmp(epd_check_verdict(&check), "busy_ok"), "a 450 ms GC16 (M5EPD's figure for the M5Paper) drove the glass");
    draw(panel, second, width, height, 1000, "moved square: DU over what changed");
    expect(s_it.last_mode == IT_MODE_DIRECT && s_it.last_area[2] < width && it_model_shows(second, false, false),
           "a changed frame is DU over less than the glass and the image holds it");
    int refreshes = s_it.refreshes;
    draw(panel, second, width, height, 1000, "the same frame again");
    expect(s_it.refreshes == refreshes, "an unchanged frame refreshes nothing");
    epd_panel_full_next(panel);
    draw(panel, first, width, height, 1000, "full_next: GC16");
    expect(s_it.last_mode == IT_MODE_GREYS, "full_next forces GC16");
    printf("partials per full %d\n", epd_panel_partials(panel));
    expect(panel->mirror(panel, true, false) == ESP_OK, "an IT8951 mirrors");
    draw(panel, second, width, height, 1000, "mirrored in x: GC16");
    expect(s_it.last_mode == IT_MODE_GREYS && it_model_shows(second, true, false), "the image holds the frame mirrored in x");
    panel->mirror(panel, false, true);
    draw(panel, first, width, height, 1000, "mirrored in y: GC16");
    draw(panel, second, width, height, 1000, "mirrored in y: DU");
    expect(s_it.last_mode == IT_MODE_DIRECT && it_model_shows(second, false, true), "a partial lands mirrored in y");
    panel->mirror(panel, false, false);
    printf("-- display off\n");
    panel->disp_on_off(panel, false);
    epd_stub_advance(500);
    flush_line();
    expect(s_it.command == IT_COMMAND_SLEEP, "display off puts the controller to sleep");
    draw(panel, first, width, height, 1000, "wake after sleep: reset, init, GC16");
    expect(s_it.last_mode == IT_MODE_GREYS && it_model_shows(first, false, false), "a wake draws a full frame");
    printf("-- refresh never ends\n");
    s_it.stuck = true;
    int before = s_done_count;
    unsigned warned = epd_stub_warnings, started = epd_stub_now_ms;
    panel->draw_bitmap(panel, 0, 0, width, height, second);
    esp_task_wdt_reset();
    flush_line();
    s_quiet = true;   /* five hundred LUTAFSR polls, all alike */
    while (s_done_count == before && epd_stub_now_ms - started < 100000) {
        epd_stub_advance(100);
    }
    s_quiet = false;
    expect(s_done_count == before + 1 && epd_stub_warnings == warned + 1, "a refresh that never ends is handed back once, said");
    expect(epd_panel_busy(panel), "LUTAFSR still reads busy when the frame is handed back");
    printf("stuck refresh handed back after %u ms\n", s_done_ms - started);
    s_it.stuck = false;
    s_it.refresh_until_ms = 0;
    free(first);
    free(second);
    panel->del(panel);
}

/* @req HW-241. VCOM is read before it is written, a write the controller ignores is said, a silent controller is no answer,
 * and the 10.3-inch glass of the Seeed boards loads whole. Printing nothing. */
/* @req HW-241. The packets epd_it8951.h sends for a bring-up and one 16x2 frame, byte for byte, against a sequence
 * recorded from the reference drivers (facts only): Waveshare IT8951-ePaper Raspberry/lib/e-Paper/EPD_IT8951.c @8640693
 * (MIT): EPD_IT8951_Init's order and one packet per argument word; Seeed_GFX Extensions/Tcon.cpp @0dfdd71 (MIT):
 * LISAR+2 then LISAR, LD_IMG_AREA, LD_IMG_END, DPY_AREA; M5GFX src/lgfx/v1/panel/Panel_IT8951.inl @504242a (BSD-2-Clause):
 * the big-endian 4 bpp argument 0x0120 and the first pixel in a word's top nibble. Each row: preamble, then its bytes. */
static const struct {
    int preamble;
    uint8_t length, bytes[16];
} IT8951_REFERENCE[] = {
    {0x6000, 2, {0x00, 0x01}},                                  /* SYS_RUN */
    {0x6000, 2, {0x03, 0x02}},                                  /* GET_DEV_INFO, then a read */
    {0x6000, 2, {0x00, 0x11}}, {0x0000, 2, {0x00, 0x04}}, {0x0000, 2, {0x00, 0x01}},   /* REG_WR I80CPCR = 1: packed writes */
    {0x6000, 2, {0x00, 0x39}}, {0x0000, 2, {0x00, 0x00}},       /* VCOM get, then a read */
    {0x6000, 2, {0x00, 0x11}}, {0x0000, 2, {0x02, 0x0a}}, {0x0000, 2, {0x00, 0x12}},   /* LISAR+2 = 0x0012 */
    {0x6000, 2, {0x00, 0x11}}, {0x0000, 2, {0x02, 0x08}}, {0x0000, 2, {0x36, 0xe0}},   /* LISAR = 0x36e0 */
    {0x6000, 2, {0x00, 0x21}}, {0x0000, 2, {0x01, 0x20}}, {0x0000, 2, {0x00, 0x00}},   /* LD_IMG_AREA: big endian, 4 bpp, x 0 */
    {0x0000, 2, {0x00, 0x00}}, {0x0000, 2, {0x00, 0x10}}, {0x0000, 2, {0x00, 0x02}},   /* y 0, 16 wide, 2 high */
    /* rows f0 0f and aa 55 (1 = white): pixel 0 in the high nibble */
    {0x0000, 16, {0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xf0, 0xf0, 0xf0, 0xf0, 0x0f, 0x0f, 0x0f, 0x0f}},
    {0x6000, 2, {0x00, 0x22}},                                  /* LD_IMG_END */
    {0x6000, 2, {0x00, 0x34}}, {0x0000, 2, {0x00, 0x00}}, {0x0000, 2, {0x00, 0x00}},   /* DPY_AREA x 0, y 0 */
    {0x0000, 2, {0x00, 0x10}}, {0x0000, 2, {0x00, 0x02}}, {0x0000, 2, {0x00, 0x02}},   /* 16 x 2, mode 2 (GC16) */
};

static int s_it_packets;
static bool s_it_reference_ok = true;

static void it_reference_send(void *context, int preamble, const uint8_t *data, size_t length)
{
    (void) context;
    size_t rows = sizeof IT8951_REFERENCE / sizeof IT8951_REFERENCE[0];
    if (s_it_packets >= (int) rows || IT8951_REFERENCE[s_it_packets].preamble != preamble || IT8951_REFERENCE[s_it_packets].length != length
        || memcmp(IT8951_REFERENCE[s_it_packets].bytes, data, length)) {
        if (s_it_reference_ok) {
            printf("IT8951 packet %d differs from the reference (preamble 0x%04x, %u bytes)\n", s_it_packets, (unsigned) preamble, (unsigned) length);
        }
        s_it_reference_ok = false;
    }
    s_it_packets++;
}

static bool it_reference_read(void *context, uint16_t *words, size_t count)
{
    (void) context;
    static const uint16_t info[4] = {16, 2, 0x36e0, 0x0012};
    for (size_t index = 0; index < count; index++) {
        words[index] = count == 1 ? 0 : index < 4 ? info[index] : 0x2020;
    }
    return true;
}

static void check_it8951_reference(void)
{
    uint8_t packet[16];
    epd_it8951_t controller = {.send = it_reference_send, .read = it_reference_read, .packet = packet, .packet_size = sizeof packet,
                               .width = 16, .height = 2};
    s_it_packets = 0;
    s_it_reference_ok = true;
    expect(epd_it8951_init(&controller) == EPD_IT_OK, "the reference bring-up reads a 16x2 controller");
    bool full = false;
    expect(epd_it8951_frame(&controller, (const uint8_t[]) {0xf0, 0x0f, 0xaa, 0x55}, NULL, &full) && full, "the first frame is full");
    expect(s_it_reference_ok && s_it_packets == (int) (sizeof IT8951_REFERENCE / sizeof IT8951_REFERENCE[0]),
           "the IT8951 packets equal the reference drivers' byte for byte");
}

static void check_it8951(void)
{
    it_model_reset(64, 32, 2500);
    s_it.ignores_voltage = true;
    epd_stub_info_lines[0] = '\0';
    unsigned warned = epd_stub_warnings;
    esp_lcd_panel_handle_t panel = it_panel(64, 32, 1400);
    expect(s_it.voltage_writes == 1 && s_it.voltage_read_before_write && s_it.voltage == 2500, "VCOM read before the write, which this one ignores");
    expect(epd_stub_warnings == warned + 1, "an ignored VCOM write is said");
    expect(strstr(epd_stub_info_lines, "firmware \"SWv_0.1.0       \", LUT \"M841_TFA2812    \", VCOM 2500 mV held") != NULL,
           "the controller's own account is logged");
    panel->del(panel);
    it_model_reset(64, 32, 2500);
    panel = it_panel(64, 32, 1400);
    expect(s_it.voltage == 1400 && s_it.voltage_reads == 2, "a VCOM write taken is read back");
    panel->del(panel);
    it_model_reset(64, 32, 2500);
    panel = it_panel(64, 32, 2500);
    expect(s_it.voltage_writes == 0, "the VCOM it already holds is not written again");
    panel->del(panel);

    it_model_reset(64, 32, 2500);
    s_it.silent = true;
    panel = it_panel(64, 32, 0);
    epd_check_t check;
    epd_panel_check(panel, &check);
    expect(check.spi_errors > 0, "a controller that answers nothing is counted against the bus");
    uint8_t *white = malloc(64 / 8 * 32);
    memset(white, 0xff, 64 / 8 * 32);
    int refreshes = s_it.refreshes;
    draw(panel, white, 64, 32, 100, "a silent IT8951 hands its frame back at the next poll, sent nothing and waited on for no cap");
    expect(s_it.refreshes == refreshes, "a silent IT8951 is sent no frame");
    free(white);
    panel->del(panel);

    it_model_reset(1872, 1404, 1400);
    panel = it_panel(1872, 1404, 0);
    uint8_t *frame = make_frame(1872, 1404, 1000, 700), *moved = make_frame(1872, 1404, 1003, 701);
    draw(panel, frame, 1872, 1404, 2000, "10.3 inch: GC16");
    draw(panel, moved, 1872, 1404, 2000, "10.3 inch: DU");
    expect(it_model_shows(moved, false, false) && s_it.last_area[0] % 8 == 0 && s_it.last_area[2] == 48,
           "the 10.3-inch glass holds the frame; the partial is the 48-pixel byte-aligned box around the move");
    free(frame);
    free(moved);
    panel->del(panel);
    free(s_it.image);
    s_it.image = NULL;
}

static void run_controller(epd_controller_t controller, int width, int height, bool colour, const char *name)
{
    s_controller = controller;
    printf("== %s %dx%d%s\n", name, width, height, colour ? " colour" : "");
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t config = {.controller = controller, .rst = RESET_PIN, .busy = BUSY_PIN, .width = width, .height = height,
                                 .colour = colour};
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_OK, "epd_panel_new");
    epd_panel_on_done(panel, on_done, NULL);
    panel->reset(panel);
    panel->init(panel);
    flush_line();
    size_t plane = (size_t) width / 8 * (size_t) height;
    uint8_t *first = make_frame(width, height, 40, 40), *second = make_frame(width, height, 120, 80);
    uint8_t *coloured = calloc(2, plane), *plain = calloc(2, plane);   /* a tri-colour frame: black plane, then colour plane */
    memcpy(coloured, first, plane);
    memset(coloured + plane + plane / 2, 0xf0, plane / 2);
    memcpy(plain, first, plane);
    unsigned settle = controller == EPD_SSD1683 ? 3000 : 5000;
    if (colour) {
        draw(panel, coloured, width, height, 40000, "colour frame");
        printf("colour outcome %d\n", epd_panel_colour_outcome(panel));
        draw(panel, plain, width, height, 40000, "black and white frame after colour");
        printf("colour outcome %d\n", epd_panel_colour_outcome(panel));
    } else {
        draw(panel, first, width, height, settle, "first frame: full");
        draw(panel, second, width, height, settle, "moved square: partial");
        draw(panel, second, width, height, settle, "the same frame again");
        epd_panel_full_next(panel);
        draw(panel, first, width, height, settle, "full_next: full");
        printf("partials per full %d\n", epd_panel_partials(panel));
        for (int count = 0; count < 12; count++) {
            draw(panel, count & 1 ? first : second, width, height, settle, "cadence");
        }
    }
    flush_line();
    printf("-- display off\n");
    panel->disp_on_off(panel, false);
    epd_stub_advance(500);
    flush_line();
    draw(panel, colour ? plain : second, width, height, colour ? 40000 : settle, "wake after sleep");
    printf("-- BUSY stuck\n");
    s_stuck = true;
    epd_stub_busy(BUSY_PIN, busy_level(), 0xffffffffu);
    int before = s_done_count;
    unsigned warned = epd_stub_warnings, started = epd_stub_now_ms;
    panel->draw_bitmap(panel, 0, 0, width, height, colour ? plain : first);
    esp_task_wdt_reset();
    expect(s_done_count == before, "a stuck BUSY does not finish early");
    while (s_done_count == before && epd_stub_now_ms - started < 100000) {
        epd_stub_advance(100);
    }
    flush_line();
    expect(s_done_count == before + 1 && epd_stub_warnings == warned + 1, "a stuck BUSY hands the frame back once, said");
    expect(epd_panel_busy(panel), "a stuck BUSY still reads working when the frame is handed back");
    printf("stuck refresh handed back after %u ms\n", s_done_ms - started);
    s_stuck = false;
    epd_stub_busy(BUSY_PIN, 0, 0);
    free(first);
    free(second);
    free(coloured);
    free(plain);
    panel->del(panel);
}

/* @req HW-228. Two bits a pixel, all white but a black square and a red bar. */
static uint8_t *make_four_frame(int width, int height, int square_x)
{
    size_t row_bytes = (size_t) width / 4;
    uint8_t *frame = malloc(row_bytes * (size_t) height);
    memset(frame, EPD_FOUR_WHITE_BYTE, row_bytes * (size_t) height);
    for (int row = 10; row < 50; row++) {
        for (int column = square_x; column < square_x + 40; column++) {
            int shift = 6 - column % 4 * 2;
            uint8_t *byte = frame + (size_t) row * row_bytes + column / 4;
            *byte = (uint8_t) ((*byte & ~(3 << shift)) | EPD_FOUR_BLACK << shift);
        }
    }
    memset(frame + 100 * row_bytes, EPD_FOUR_RED * 0x55, row_bytes * 8);
    return frame;
}

/* @req HW-228. The JD79676's bring-up and frame against Seeed_GFX2's Driver_JD79676 (MIT, @003737e5), byte for byte: each command
 * with its first data bytes, a wait as W. */
static char s_sequence[512];
static void record_sequence(void *context, int command, const uint8_t *data, size_t length)
{
    (void) context;
    size_t used = strlen(s_sequence);
    if (command == EPD_UC_WAIT) {
        snprintf(s_sequence + used, sizeof s_sequence - used, "W;");
        return;
    }
    used += (size_t) snprintf(s_sequence + used, sizeof s_sequence - used, "%02X", command);
    for (size_t index = 0; index < length && index < 8; index++) {
        used += (size_t) snprintf(s_sequence + used, sizeof s_sequence - used, " %02X", data[index]);
    }
    snprintf(s_sequence + used, sizeof s_sequence - used, "%s;", length > 8 ? " .." : "");
}

static void check_jd79676_sequence(void)
{
    static uint8_t frame[128 / 4 * 250];
    memset(frame, EPD_FOUR_WHITE_BYTE, sizeof frame);
    epd_uc8179_t stream = {.send = record_sequence, .width = 128, .height = 250};
    s_sequence[0] = '\0';
    epd_jd79676_init(&stream);
    expect(!strcmp(s_sequence, "4D 78;00 0F 29;01 07;03 10 54 44;06 0F 0A 2F 25 22 2E 21;50 37;60 02 02;61 00 80 00 FA;E7 1C;E3 22;"
                               "B4 D0;B5 03;E9 01;30 08;"), "the JD79676 init is Seeed's, byte for byte");
    s_sequence[0] = '\0';
    epd_jd79676_frame(&stream, frame);
    epd_jd79676_rest(&stream);
    expect(!strcmp(s_sequence, "04;W;10 55 55 55 55 55 55 55 55 ..;12 00;02;"), "a frame: PON, wait, DTM1 with the whole frame, DRF 00, then POF");
    expect(epd_jd79676_frame_bytes(128, 250) == sizeof frame, "a 128x250 frame is 8,000 bytes");
    s_sequence[0] = '\0';
    epd_jd79676_sleep(&stream);
    expect(!strcmp(s_sequence, "02;W;07 A5;"), "sleep: POF, wait, deep sleep with its check byte");
    /* The pixel codes as GxEPD2 src/GxEPD2_4C.h @de82887 (GPL-3.0, facts only) and Seeed_GFX TFT_Drivers/JD79676_Defines.h
     * COLOR_GET @0dfdd71 (MIT) send them: black 00, white 01, yellow 10, red 11. */
    expect(EPD_FOUR_BLACK == 0 && EPD_FOUR_WHITE == 1 && EPD_FOUR_YELLOW == 2 && EPD_FOUR_RED == 3 && EPD_FOUR_WHITE_BYTE == 0x55,
           "the four codes are the reference drivers' two-bit codes");
}

/* @req HW-228. The four-colour row on the fakes: BUSY_N low, full refreshes only, POF after each, sleep and wake, a stuck BUSY. */
static void run_jd79676(void)
{
    const int width = 128, height = 250;
    s_controller = EPD_JD79676;
    printf("== jd79676 %dx%d four colours\n", width, height);
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t config = {.controller = EPD_JD79676, .rst = RESET_PIN, .busy = BUSY_PIN, .width = width, .height = height};
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_OK, "epd_panel_new for a JD79676");
    expect(epd_panel_pixel_bits(panel) == 2 && epd_panel_partials(panel) == 0, "a JD79676 takes two bits a pixel and no partials");
    config.colour = true;
    esp_lcd_panel_handle_t refused = NULL;
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &refused) == ESP_ERR_NOT_SUPPORTED, "a JD79676 has no tri-colour plane");
    epd_panel_on_done(panel, on_done, NULL);
    panel->reset(panel);
    panel->init(panel);
    flush_line();
    uint8_t *first = make_four_frame(width, height, 20), *second = make_four_frame(width, height, 60);
    draw(panel, first, width, height, 30000, "first frame: full");
    draw(panel, second, width, height, 30000, "moved square: full again");
    flush_line();
    printf("-- display off\n");
    panel->disp_on_off(panel, false);
    epd_stub_advance(500);
    flush_line();
    draw(panel, first, width, height, 30000, "wake after sleep");
    printf("-- BUSY stuck\n");
    s_stuck = true;
    epd_stub_busy(BUSY_PIN, 0, 0xffffffffu);
    int before = s_done_count;
    unsigned started = epd_stub_now_ms;
    panel->draw_bitmap(panel, 0, 0, width, height, second);
    esp_task_wdt_reset();
    while (s_done_count == before && epd_stub_now_ms - started < 150000) {   /* three 35 s caps: before, PON, the refresh */
        epd_stub_advance(100);
    }
    flush_line();
    expect(s_done_count == before + 1 && epd_panel_busy(panel), "a stuck BUSY_N hands the frame back once, still working");
    printf("stuck refresh handed back after %u ms\n", s_done_ms - started);
    s_stuck = false;
    epd_stub_busy(BUSY_PIN, 0, 0);
    free(first);
    free(second);
    panel->del(panel);
}

#if CONFIG_BOARD_IO_EPD_GREY4
/* @req HW-207. Four greys through the panel: init, a frame of four bands twice (each a full refresh), sleep and wake. */
static void run_grey(void)
{
    enum { WIDTH = 800, HEIGHT = 480 };
    s_controller = EPD_UC8179;
    printf("== uc8179 %dx%d four greys\n", WIDTH, HEIGHT);
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t config = {.controller = EPD_SSD1683, .rst = RESET_PIN, .busy = BUSY_PIN, .width = WIDTH, .height = HEIGHT,
                                 .grey = true};
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_ERR_NOT_SUPPORTED, "four greys on an SSD1683 are refused");
    config.controller = EPD_UC8179;
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_OK, "epd_panel_new, four greys");
    epd_panel_on_done(panel, on_done, NULL);
    panel->reset(panel);
    panel->init(panel);
    flush_line();
    size_t plane = (size_t) WIDTH / 8 * HEIGHT;
    uint8_t *luminance = malloc((size_t) WIDTH * HEIGHT), *planes = malloc(2 * plane);
    for (int row = 0; row < HEIGHT; row++) {
        memset(luminance + (size_t) row * WIDTH, row / (HEIGHT / 4) * 85, WIDTH);
    }
    epd_uc8179_grey_planes(luminance, WIDTH, HEIGHT, WIDTH, planes, planes + plane);
    draw(panel, planes, WIDTH, HEIGHT, 5000, "four bands: full");
    draw(panel, planes, WIDTH, HEIGHT, 5000, "the same frame again: full, never skipped");
    expect(epd_panel_partials(panel) == 0, "four greys report no partial refreshes");
    printf("-- display off\n");
    panel->disp_on_off(panel, false);
    epd_stub_advance(500);
    flush_line();
    draw(panel, planes, WIDTH, HEIGHT, 5000, "wake after sleep");
    free(luminance);
    free(planes);
    panel->del(panel);
}
#endif

static uint8_t s_grey_log[2048];
static size_t s_grey_logged;

/* Every command as its byte, 0xfe for a wait, then its data: one string the vendor's sequence is compared with. */
static void grey_capture(void *context, int command, const uint8_t *data, size_t length)
{
    (void) context;
    if (command == EPD_UC_WAIT) {
        command = 0xfe;
    }
    if (command >= 0 && s_grey_logged < sizeof s_grey_log) {
        s_grey_log[s_grey_logged++] = (uint8_t) command;
    }
    for (size_t index = 0; index < length && s_grey_logged < sizeof s_grey_log; index++) {
        s_grey_log[s_grey_logged++] = data[index];
    }
}

/* @req HW-207. The grey init equals Seeed_GFX's EPD_INIT_GRAY register branch for 800x480 (UC8179_Defines.h @0dfdd713), PON
 * moved to the frame; the frame sends the vendor's last CDI, the planes and DRF; the planes split a level as its push does. */
static void check_grey_stream(void)
{
    epd_uc8179_t sequence = {.send = grey_capture, .width = 800, .height = 480, .partials = 3};
    epd_uc8179_grey_init(&sequence);
    static const uint8_t head[] = {0x01, 0x07, 0x17, 0x3f, 0x3f, 0x07, 0x30, 0x06, 0x82, 0x12, 0x06, 0x27, 0x27, 0x28, 0x17,
                                   0x00, 0x3f, 0xe3, 0x88, 0x50, 0x10, 0x07, 0x52, 0x00, 0x61, 0x03, 0x20, 0x01, 0xe0};
    expect(s_grey_logged == sizeof head + 5 * (1 + UC_GREY_LUT_BYTES) && !memcmp(s_grey_log, head, sizeof head),
           "the grey init is the vendor's registers in the vendor's order");
    static const uint8_t first_bytes[5] = {0x26, 0x15, 0x2a, 0x16, 0x26};   /* each LUT's first byte, as the vendor lists them */
    for (int table_index = 0; table_index < 5; table_index++) {
        const uint8_t *at = s_grey_log + sizeof head + (size_t) table_index * (1 + UC_GREY_LUT_BYTES);
        expect(at[0] == 0x20 + table_index && (table_index == 0 || at[1] == first_bytes[table_index]), "LUTC, WW, KW, WK, KK in turn");
    }
    expect(s_grey_log[sizeof head + 1 + 2] == 0x06 && s_grey_log[s_grey_logged - 1] == 0x01, "the VCOM LUT and the KK LUT end as listed");
    /* Every byte of the init, LUTs included, against Seeed_GFX TFT_Drivers/UC8179_Defines.h @0dfdd71 (FreeBSD/MIT, NOTICE):
     * EPD_INIT_GRAY's register branch for 800x480 without its PON, then EPD_WRITE_LUT_GRAY's LUT_VCOM/WW/KW/WK/KK_GRAY. The
     * same register values are in Seeed_GFX2 src/driver/epaper/Driver_UC8179.cpp @81680a7 (MIT). */
    static const uint8_t vendor[] = {
    0x01, 0x07, 0x17, 0x3f, 0x3f, 0x07, 0x30, 0x06, 0x82, 0x12, 0x06, 0x27, 0x27, 0x28, 0x17, 0x00, 0x3f, 0xe3,
    0x88, 0x50, 0x10, 0x07, 0x52, 0x00, 0x61, 0x03, 0x20, 0x01, 0xe0, 0x20, 0x00, 0x00, 0x06, 0x08, 0x07, 0x01,
    0x00, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x00, 0x03, 0x03, 0x00, 0x00, 0x03, 0x00, 0x05, 0x09, 0x06, 0x06, 0x01,
    0x00, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x00, 0x0a, 0x11, 0x06, 0x07, 0x01, 0x00, 0x02, 0x01, 0x02, 0x01, 0x01,
    0x21, 0x15, 0x00, 0x06, 0x08, 0x07, 0x01, 0x54, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x90, 0x03, 0x03, 0x00, 0x00,
    0x03, 0x2a, 0x05, 0x09, 0x06, 0x06, 0x01, 0xaa, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x00, 0x0a, 0x11, 0x06, 0x07,
    0x01, 0x28, 0x02, 0x01, 0x02, 0x01, 0x01, 0x22, 0x2a, 0x00, 0x06, 0x08, 0x07, 0x01, 0x59, 0x06, 0x0a, 0x0b,
    0x0a, 0x01, 0x90, 0x03, 0x03, 0x00, 0x00, 0x03, 0x5a, 0x05, 0x09, 0x06, 0x06, 0x01, 0xa8, 0x02, 0x02, 0x0a,
    0x0a, 0x01, 0x45, 0x0a, 0x11, 0x06, 0x07, 0x01, 0xa8, 0x02, 0x01, 0x02, 0x01, 0x01, 0x23, 0x16, 0x00, 0x06,
    0x08, 0x07, 0x01, 0xa0, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x90, 0x03, 0x03, 0x00, 0x00, 0x03, 0x99, 0x05, 0x09,
    0x06, 0x06, 0x01, 0xa0, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x40, 0x0a, 0x11, 0x06, 0x07, 0x01, 0x20, 0x02, 0x01,
    0x02, 0x01, 0x01, 0x24, 0x26, 0x00, 0x06, 0x08, 0x07, 0x01, 0x6a, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x90, 0x03,
    0x03, 0x00, 0x00, 0x03, 0x65, 0x05, 0x09, 0x06, 0x06, 0x01, 0x50, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x10, 0x0a,
    0x11, 0x06, 0x07, 0x01, 0x10, 0x02, 0x01, 0x02, 0x01, 0x01,
    };
    expect(s_grey_logged == sizeof vendor && !memcmp(s_grey_log, vendor, sizeof vendor), "the grey init equals the vendor's, every byte");

    uint8_t levels[16] = {0, 85, 170, 255, 42, 43, 127, 128, 212, 213, 255, 255, 0, 0, 0, 0};
    uint8_t low[2], high[2];
    epd_uc8179_grey_planes(levels, 16, 1, 16, low, high);
    expect(low[0] == 0x56 && high[0] == 0x31, "levels 0 1 2 3, then 42 43 127 128 rounded to 0 1 1 2");
    expect(low[1] == 0x70 && high[1] == 0xf0, "212 rounds to 2, 213 to 3; white is both bits, black neither");
    uint8_t edge_low, edge_high;
    epd_uc8179_grey_planes(levels, 3, 1, 3, &edge_low, &edge_high);
    expect(edge_low == 0x5f && edge_high == 0x3f, "pixels past the width are white");

    s_grey_logged = 0;
    uint8_t plane_low[100] = {0}, plane_high[100] = {0};
    epd_uc8179_t small = {.send = grey_capture, .width = 80, .height = 10, .partials = 3};
    epd_uc8179_frame_grey(&small, plane_low, plane_high);
    static const uint8_t frame_head[] = {0x04, 0xfe, 0x50, 0xa9, 0x07, 0x10};
    expect(!memcmp(s_grey_log, frame_head, sizeof frame_head) && s_grey_log[sizeof frame_head + 100] == 0x13
               && s_grey_log[s_grey_logged - 1] == 0x12 && s_grey_logged == sizeof frame_head + 100 + 1 + 100 + 1,
           "PON, wait, CDI, OLD, NEW, DRF and nothing else");
    expect(small.partials == -1 && !small.partial, "after a grey frame the next black and white one is full");
}

/* @req HW-133. A check whose BUSY settled after power_on_ms and busy_ms, under a line both pulls read high: driven. */
static epd_check_t settled(int power_on_ms, int busy_ms)
{
    epd_check_t check;
    epd_check_clear(&check, false);
    check.pull_up = check.pull_down = 1;
    check.power_on_ms = power_on_ms;
    check.busy_ms = busy_ms;
    check.first = EPD_FIRST_SETTLED;
    return check;
}

static bool verdict_is(const epd_check_t *check, const char *verdict)
{
    return !strcmp(epd_check_verdict(check), verdict);
}

/* @req HW-133. Every verdict from synthetic facts, the object's shape and bound, and the trace's arithmetic. */
static void check_verdicts(void)
{
    epd_check_t check;
    epd_check_clear(&check, false);
    expect(verdict_is(&check, "no_refresh") && !strcmp(epd_check_state(&check), "none"), "nothing sent yet is no refresh");
    check.first = EPD_FIRST_SENT;
    expect(verdict_is(&check, "refreshing"), "a refresh in flight is not judged");
    check = settled(120, 3560);
    expect(verdict_is(&check, "busy_ok"), "120 ms of PON and 3.56 s of refresh is a working controller");
    check = settled(10, 20);
    expect(verdict_is(&check, "no_answer"), "30 ms of BUSY in all is no answer");
    check = settled(-1, -1);
    expect(verdict_is(&check, "no_answer"), "unmeasured counts as no answer, never as ok");
    check = settled(100, 200);
    expect(verdict_is(&check, "busy_short"), "a full refresh under 0.5 s did not drive the glass");
    check.pull_down = 0;
    expect(epd_check_undriven(&check) && verdict_is(&check, "busy_undriven"), "BUSY following both pulls is undriven");
    check.first = EPD_FIRST_CAPPED;
    expect(verdict_is(&check, "busy_stuck"), "the cap running out is a stuck BUSY, whatever the pulls said");
    epd_check_clear(&check, true);
    check.first = EPD_FIRST_SETTLED;
    expect(strstr(epd_check_hint(&check), "never went low") != NULL, "an active-low BUSY that never fell says low");
    epd_check_clear(&check, false);
    check.first = EPD_FIRST_SETTLED;
    expect(strstr(epd_check_hint(&check), "never went high") != NULL, "an active-high BUSY that never rose says high");

    char out[EPD_CHECK_JSON_MAX];
    check = settled(118, 3560);
    snprintf(check.power, sizeof(check.power), "43:1 table");
    check.power_to_reset_ms = 187;
    check.commands = 19;
    expect(epd_check_json(&check, out, sizeof(out)) > 0 &&
               !strcmp(out, "{\"first\":\"settled\",\"verdict\":\"busy_ok\",\"power\":\"43:1 table\",\"to_reset_ms\":187,"
                            "\"pull\":[1,1],\"after_reset\":-1,\"commands\":19,\"spi_errors\":0,\"before\":-1,\"power_on_ms\":118,"
                            "\"busy_ms\":3560}"),
           "the object up/device and the console carry");
    epd_check_t widest = settled(-2147483647, -2147483647);
    memset(widest.power, 'x', sizeof(widest.power) - 1);
    widest.power_to_reset_ms = widest.commands = widest.spi_errors = -2147483647;
    widest.pull_up = widest.pull_down = widest.before = widest.after_reset = SCHAR_MIN;
    widest.first = EPD_FIRST_CAPPED;
    expect(epd_check_json(&widest, out, sizeof(out)) > 0, "the widest object fits EPD_CHECK_JSON_MAX");
    char small[40];
    expect(epd_check_json(&widest, small, sizeof(small)) == -1, "an object that does not fit is refused, never cut");

    epd_trace_t trace;
    epd_trace_begin(&trace, 1);
    for (int at_ms = 0; at_ms < 400; at_ms += 20) {
        epd_trace_sample(&trace, at_ms, at_ms >= 20 && at_ms < 160 ? 0 : 1, at_ms >= 20 && at_ms < 160);
    }
    trace.idle_ms = 160;
    expect(trace.active_ms == 20 && epd_trace_busy_ms(&trace) == 140 && !strcmp(trace.levels, "1000000011111111"),
           "BUSY active from the first poll to 160 ms is 140 ms, sixteen levels kept");
    epd_trace_begin(&trace, 1);
    epd_trace_sample(&trace, 0, 1, false);
    trace.idle_ms = 20;
    expect(trace.active_ms == -1 && epd_trace_busy_ms(&trace) == 0, "BUSY never active is -1 and 0 ms");
}

/* @req HW-205. The bytes of the commands where the SSD1677 and SSD2677 streams differ from the SSD1683's, against Seeed's
 * reference values; the golden trace above carries only their hashes. */
static uint8_t s_sent[16][8];
static size_t s_sent_length[16];
static int s_sent_command[16], s_sent_count;

static void record(void *context, int command, const uint8_t *data, size_t length)
{
    (void) context;
    if (command < 0 || command >= 0x100 || s_sent_count >= 16) {
        return;
    }
    s_sent_command[s_sent_count] = command;
    s_sent_length[s_sent_count] = length;
    memcpy(s_sent[s_sent_count], data, length < 8 ? length : 8);
    s_sent_count++;
}

static bool sent(int command, const uint8_t *bytes, size_t length)
{
    for (int index = 0; index < s_sent_count; index++) {
        if (s_sent_command[index] == command && s_sent_length[index] == length && !memcmp(s_sent[index], bytes, length)) {
            return true;
        }
    }
    return false;
}

static int read_temperature(void *context, int command)
{
    (void) context;
    (void) command;
    return 35;
}

static void check_ssd1677_bytes(void)
{
    epd_ssd1683_t stream_1677 = {.send = record, .width = 800, .height = 480, .partials = -1};
    epd_ssd1683_set_wide(&stream_1677, true);
    s_sent_count = 0;
    epd_ssd1683_init(&stream_1677);
    epd_ssd1683_window(&stream_1677);
    expect(sent(0x01, (const uint8_t[]) {0xdf, 0x01, 0x02}, 3), "SSD1677 driver output: 480 gates, third byte 0x02");
    expect(sent(0x0c, (const uint8_t[]) {0xae, 0xc7, 0xc3, 0xc0, 0x80}, 5), "SSD1677 soft start");
    expect(sent(0x44, (const uint8_t[]) {0x00, 0x00, 0x1f, 0x03}, 4), "SSD1677 x window in pixels, 0 to 799");
    expect(sent(0x45, (const uint8_t[]) {0x00, 0x00, 0xdf, 0x01}, 4), "SSD1677 y window, 0 to 479");
    epd_ssd1683_t narrow = {.send = record, .width = 400, .height = 300, .partials = -1};
    s_sent_count = 0;
    epd_ssd1683_init(&narrow);
    epd_ssd1683_window(&narrow);
    expect(sent(0x44, (const uint8_t[]) {0x00, 0x31}, 2) && !sent(0x0c, (const uint8_t[]) {0xae, 0xc7, 0xc3, 0xc0, 0x80}, 5),
           "an SSD1683 keeps its byte-wide x window and no soft start");
}

/* @req HW-205. An SSD1677 frame with its gates scanned from the last row (panel.mirror_y), command by command, against values
 * recorded from the references (facts only): GxEPD2 src/gdeq/GxEPD2_426_GDEQ0426T82.cpp and src/gdem/GxEPD2_397_GDEM0397T81.cpp
 * @de82887 (GPL-3.0): 0x18, 0x0C, 0x01 and 0x3C values, entry mode 0x01 with the y window and counter from the last row,
 * 0x22 0xF7; open-x4-epaper community-sdk libs/display/EInkDisplay/src/EInkDisplay.cpp @7d86603 (MIT) setRamArea: the same
 * window; M5GFX src/lgfx/v1/panel/Panel_SSD1677.inl @504242a (BSD-2-Clause) _set_ram_area: the same. GxEPD2 sends 0x18 and
 * 0x0C before 0x01 and 0x21 as {0x40, 0x00}; Seeed and Waveshare send no 0x21 (reset value 0x00), which ours keeps. */
static const int SSD1677_REFERENCE[][7] = {
    {0x01, 3, 0xdf, 0x01, 0x02}, {0x3c, 1, 0x01}, {0x18, 1, 0x80}, {0x0c, 5, 0xae, 0xc7, 0xc3, 0xc0, 0x80},
    {0x11, 1, 0x01}, {0x44, 4, 0x00, 0x00, 0x1f, 0x03}, {0x45, 4, 0xdf, 0x01, 0x00, 0x00},
    {0x4e, 2, 0x00, 0x00}, {0x4f, 2, 0xdf, 0x01}, {0x24, -1}, {0x4e, 2, 0x00, 0x00}, {0x4f, 2, 0xdf, 0x01}, {0x26, -1},
    {0x21, 2, 0x00, 0x00}, {0x22, 1, 0xf7}, {0x20, 0}, {-1},
};

static int s_1677_index;
static bool s_1677_ok;

static void record_1677(void *context, int command, const uint8_t *data, size_t length)
{
    (void) context;
    const int *row = SSD1677_REFERENCE[s_1677_index];
    bool same = row[0] == command && (row[1] < 0 || (size_t) row[1] == length);
    for (size_t index = 0; same && row[1] >= 0 && index < length; index++) {
        same = row[2 + index] == data[index];
    }
    if (!same && s_1677_ok) {
        printf("SSD1677 command %d (0x%02x) differs from the reference\n", s_1677_index, (unsigned) command);
    }
    s_1677_ok = s_1677_ok && same;
    s_1677_index += row[0] >= 0;
}

static void check_ssd1677_reference(void)
{
    static uint8_t frame[800 / 8 * 480];
    epd_ssd1683_t stream = {.send = record_1677, .width = 800, .height = 480, .partials = -1, .reverse_y = true};
    epd_ssd1683_set_wide(&stream, true);
    s_1677_index = 0;
    s_1677_ok = true;
    epd_ssd1683_init(&stream);
    expect(epd_ssd1683_frame(&stream, frame, NULL), "the first SSD1677 frame is full");
    expect(s_1677_ok && SSD1677_REFERENCE[s_1677_index][0] == -1, "the SSD1677 commands equal the references' byte for byte");
}

static void check_ssd2677_bytes(void)
{
    uint8_t pair[2];
    ssd2677_pack(0xf0, 0xf0, pair);
    expect(pair[0] == 0xff && pair[1] == 0x00, "a full frame's byte: white 11, black 00, MSB first");
    ssd2677_pack(0xf0, 0xcc, pair);
    expect(pair[0] == 0xfa && pair[1] == 0x50, "a partial's byte: (old, new) pairs");
    expect(epd_ssd2677_waveform(5, true) == 0xe8 && epd_ssd2677_waveform(15, true) == 0xeb && epd_ssd2677_waveform(25, true) == 0xee
               && epd_ssd2677_waveform(35, true) == 0xf1 && epd_ssd2677_waveform(200, true) == 0xe8 && epd_ssd2677_waveform(-1, true) == 0xe8,
           "full waveforms per Seeed's buckets, a bad reading the coldest");
    expect(epd_ssd2677_waveform(10, false) == 0x08 && epd_ssd2677_waveform(20, false) == 0x0f && epd_ssd2677_waveform(30, false) == 0x19
               && epd_ssd2677_waveform(127, false) == 0x23, "partial waveforms per Seeed's buckets");
    epd_ssd2677_t controller = {.send = record, .read = read_temperature, .width = 16, .height = 1, .partials = -1};
    s_sent_count = 0;
    epd_ssd2677_init(&controller);
    expect(sent(0x00, (const uint8_t[]) {0x2f, 0x0e}, 2) && sent(0x61, (const uint8_t[]) {0x03, 0x20, 0x02, 0xa8}, 4),
           "SSD2677 PSR and resolution as Seeed's reference sends them");
    uint8_t frame[2] = {0x0f, 0xff};
    s_sent_count = 0;
    expect(epd_ssd2677_frame(&controller, frame, NULL), "the first SSD2677 frame is full");
    expect(sent(0xe6, (const uint8_t[]) {0xf1}, 1) && sent(0x12, (const uint8_t[]) {0x00}, 1) && sent(0x04, NULL, 0),
           "a full SSD2677 frame at 35 C: waveform 0xF1, PON, then DRF");
}

typedef enum { PANEL_LIVE, PANEL_SILENT, PANEL_UNPOWERED, PANEL_STUCK } panel_kind_t;

/* @req HW-133. One panel brought up and asked for a frame: what its check says once the refresh has ended or been capped. */
static epd_check_t bring_up(epd_controller_t controller, int width, int height, panel_kind_t kind)
{
    s_controller = controller;
    s_stuck = kind != PANEL_LIVE;
    epd_stub_busy_floating = kind == PANEL_UNPOWERED;
    epd_stub_busy(BUSY_PIN, busy_level(), 0);
    epd_stub_info_lines[0] = '\0';
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t config = {.controller = controller, .rst = RESET_PIN, .busy = BUSY_PIN, .width = width, .height = height,
                                 .ssd1677_part = s_part};
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_OK, "epd_panel_new for the check");
    epd_panel_on_done(panel, on_done, NULL);
    panel->reset(panel);
    panel->init(panel);
    uint8_t *frame = make_frame(width, height, 40, 40);
    if (kind == PANEL_STUCK) {
        epd_stub_busy(BUSY_PIN, busy_level(), 0xffffffffu);
    }
    int before = s_done_count;
    panel->draw_bitmap(panel, 0, 0, width, height, frame);
    esp_task_wdt_reset();
    for (unsigned waited = 0; s_done_count == before && waited < 60000; waited += 100) {
        epd_stub_advance(100);
    }
    epd_check_t check;
    epd_panel_check(panel, &check);
    free(frame);
    panel->del(panel);
    s_stuck = false;
    epd_stub_busy_floating = 0;
    epd_stub_busy(BUSY_PIN, 0, 0);
    return check;
}

/* @req HW-133. A live SSD1683 and UC8179: busy_ok, the pulls, the power enable and the log lines. */
static void check_live_panels(void)
{
    epd_panel_note_power(43, 1, false);
    epd_check_t check = bring_up(EPD_SSD1683, 400, 300, PANEL_LIVE);
    expect(verdict_is(&check, "busy_ok") && !check.active_low, "a live SSD1683 is busy_ok, BUSY active high");
    expect(check.busy_ms >= SSD1683_REFRESH_MS - 40 && check.busy_ms <= SSD1683_REFRESH_MS + 40,
           "BUSY high about as long as its refresh");
    expect(check.pull_up == 0 && check.pull_down == 0, "a driven BUSY reads low under both pulls");
    expect(check.commands > 5 && check.spi_errors == 0, "the bring-up's commands counted, none refused");
    expect(!strcmp(check.power, "43:1 table") && check.power_to_reset_ms >= 0, "the power enable named, with its time to the reset");
    expect(strstr(epd_stub_info_lines, "BUSY reads 0 under a pull-up and 0 under a pull-down") != NULL, "the reset is logged");
    expect(strstr(epd_stub_info_lines, "busy_ok - BUSY was active as long as a full refresh takes") != NULL,
           "the first refresh is logged with its verdict");
    check = bring_up(EPD_UC8179, 800, 480, PANEL_LIVE);
    expect(verdict_is(&check, "busy_ok") && check.active_low, "a live UC8179 (TRMNL) is busy_ok, BUSY_N active low");
    expect(check.power_on_ms >= 35 && check.busy_ms >= UC8179_REFRESH_MS - 40, "BUSY_N low through PON and the refresh");
    s_chip_id = EPD_SSD2677_CHIP_ID;
    check = bring_up(EPD_SSD1677, 800, 480, PANEL_LIVE);
    expect(verdict_is(&check, "busy_ok") && check.active_low, "an SSD2677 answering 0x07 is busy_ok, BUSY_N active low");
    expect(strstr(epd_stub_info_lines, "chip id 0x07 to 0x70: driven as SSD2677") != NULL, "the chip id and the pick are logged");
    s_chip_id = 0x00;
    check = bring_up(EPD_SSD1677, 800, 480, PANEL_LIVE);
    expect(verdict_is(&check, "busy_ok") && !check.active_low, "an SSD1677 answering 0x00 is busy_ok, BUSY active high");
    expect(strstr(epd_stub_info_lines, "driven as SSD1677") != NULL, "an SSD1677 is named as such");
    /* @req HW-205. A board naming one part (no line back): that part, nothing read; an SSD2677 takes 25 C's waveform. */
    s_part = BOARD_IO_SSD1677_NAMED;
    s_reads = 0;
    check = bring_up(EPD_SSD1677, 800, 480, PANEL_LIVE);
    expect(verdict_is(&check, "busy_ok") && !check.active_low && s_reads == 0, "a named SSD1677 is busy_ok, BUSY active high, unread");
    expect(strstr(epd_stub_info_lines, "chip id") == NULL, "no chip id is claimed for a named part");
    s_part = BOARD_IO_SSD2677_NAMED;
    s_chip_id = EPD_SSD2677_CHIP_ID;   /* the fake BUSY's polarity; the driver must not read it */
    s_reads = 0;
    s_waveform = -1;
    check = bring_up(EPD_SSD1677, 800, 480, PANEL_LIVE);
    expect(verdict_is(&check, "busy_ok") && check.active_low && s_reads == 0, "a named SSD2677 is busy_ok, BUSY_N active low, unread");
    expect(s_waveform == epd_ssd2677_waveform(25, true), "an unread SSD2677 loads the 25 C full waveform");
    s_part = BOARD_IO_SSD1677_BY_CHIP_ID;
    s_chip_id = 0x00;
}

/* @req HW-133. Silent, unpowered and stuck panels each get their own verdict. */
static void check_failing_panels(void)
{
    epd_check_t check = bring_up(EPD_UC8179, 800, 480, PANEL_SILENT);
    expect(verdict_is(&check, "no_answer"), "a UC8179 that holds BUSY_N idle is no answer");
    expect(strstr(epd_check_hint(&check), "never went low") != NULL, "and says BUSY never went low");
    check = bring_up(EPD_UC8179, 800, 480, PANEL_UNPOWERED);
    expect(verdict_is(&check, "busy_undriven") && check.pull_up == 1 && check.pull_down == 0,
           "an unpowered UC8179: BUSY follows both pulls");
    expect(strstr(epd_stub_info_lines, "(nothing drives it)") != NULL, "the reset line says nothing drives BUSY");
    check = bring_up(EPD_SSD1683, 400, 300, PANEL_SILENT);
    expect(check.first == EPD_FIRST_SETTLED && verdict_is(&check, "no_answer"), "an SSD1683 that never raises BUSY is no answer");
    check = bring_up(EPD_SSD1683, 400, 300, PANEL_STUCK);
    expect(check.first == EPD_FIRST_CAPPED && verdict_is(&check, "busy_stuck"), "BUSY held to the cap is busy_stuck");
}

/* @req HW-133. A panel never drawn on says so once, 30 s after it started. */
static void check_late_notice(void)
{
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t config = {.controller = EPD_SSD1683, .rst = RESET_PIN, .busy = BUSY_PIN, .width = 400, .height = 300};
    expect(epd_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_OK, "epd_panel_new, never drawn");
    unsigned warned = epd_stub_warnings;
    epd_stub_advance(29000);
    expect(epd_stub_warnings == warned, "no warning before 30 s");
    epd_stub_advance(60000);
    expect(epd_stub_warnings == warned + 1, "no first refresh in 30 s is said once");
    panel->del(panel);
}

int main(void)
{
    epd_stub_on_tx = on_tx;
    epd_stub_on_gpio = on_gpio;
    run_controller(EPD_SSD1683, 400, 300, false, "ssd1683");
    run_controller(EPD_UC8179, 800, 480, false, "uc8179");
#if PANEL_EPD_COLOUR
    run_controller(EPD_SSD1683, 400, 300, true, "ssd1683");
#endif
    /* @req HW-205. The SSD1677 row, appended so the streams above stay byte for byte: an SSD1677, then an SSD2677. */
    epd_stub_on_rx = on_rx;
    s_controller = EPD_SSD1677;
    s_chip_id = 0x00;   /* an SSD1677 does not answer 07h */
    epd_stub_busy(BUSY_PIN, busy_level(), 0);
    run_controller(EPD_SSD1677, 800, 480, false, "ssd1677");
    s_chip_id = EPD_SSD2677_CHIP_ID;
    epd_stub_busy(BUSY_PIN, busy_level(), 0);
    run_controller(EPD_SSD1677, 800, 480, false, "ssd2677");
#if CONFIG_BOARD_IO_EPD_GREY4
    s_controller = EPD_UC8179;   /* @req HW-207. The four greys last, so the streams above stay byte for byte. */
    epd_stub_busy(BUSY_PIN, busy_level(), 0);
    run_grey();
#endif
    s_controller = EPD_SSD1683;
    epd_stub_busy(BUSY_PIN, busy_level(), 0);
#if CONFIG_BOARD_IO_DRIVER_SSD1683_CASCADE
    run_controller(EPD_SSD1683, 792, 272, false, "ssd1683 cascade");   /* @req HW-236 */
#endif
#if CONFIG_BOARD_IO_DRIVER_JD79676
    run_jd79676();
    check_jd79676_sequence();
#endif
#if CONFIG_BOARD_IO_DRIVER_IT8951
    epd_stub_on_read = on_read;
    run_it8951(128, 64);
#endif
    expect(epd_stub_unfed_peak_ms < 30000, "no wait on the display task outlasts the display watchdog without a feed");
    check_verdicts();
    check_ssd1677_bytes();
    check_ssd1677_reference();
    check_ssd2677_bytes();
    check_grey_stream();
    s_quiet = true;
    check_live_panels();
    check_failing_panels();
    check_late_notice();
#if CONFIG_BOARD_IO_DRIVER_IT8951
    check_it8951_reference();
    check_it8951();
#endif
    s_quiet = false;
    return s_failures ? 1 : 0;
}
