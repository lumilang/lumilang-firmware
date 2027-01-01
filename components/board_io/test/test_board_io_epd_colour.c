/* @req HW-251. epd_panel.c driving a 4 bpp colour e-paper on the fakes of epd_stub/: every vendor table equals the bytes its board
 * document cites, two controllers get their own commands and their half of each row, each data phase in one chip select frame, inks
 * go out as each controller's codes, turned when mirrored, and the refresh waits on BUSY_N with POF after it. Prints one line per
 * profile; a failure exits 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_colour.h"
#include "epd_panel.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"
#include "esp_task_wdt.h"

#define BUSY_PIN 6
#define RESET_PIN 5
#define PANEL_IO ((esp_lcd_panel_io_handle_t) 1)
#define MASTER_SELECT 10
#define SLAVE_SELECT 11
#define LOG_MAX 200000

static int s_failures;

static void expect(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        s_failures++;
    }
}

/* Every command as "S:CC PP PP" (S: M master, S slave, B both, ? none of two), data phases counted and hashed apart. */
static char s_log[LOG_MAX];
static size_t s_log_used;
static unsigned s_data_bytes[3];
static uint8_t s_first_data[3], s_last_data[3];
static bool s_in_data, s_dual, s_frame_broken;
static int s_select_level[2] = {1, 1};

/* A chip select rising inside a data phase ends its frame: in standard 4-wire SPI the next byte would be read as a command. */
static bool s_uc8159;   /* model a UC8159: BUSY_N falls on a bare POF and stays low until a reset */

static void on_gpio(int pin, int level)
{
    if (pin == RESET_PIN && level && s_uc8159) {
        epd_stub_busy(BUSY_PIN, 0, epd_stub_now_ms + 5);
    }
    if (pin == MASTER_SELECT || pin == SLAVE_SELECT) {
        s_select_level[pin == SLAVE_SELECT] = level;
        s_frame_broken |= s_in_data && level;
    }
}

static char side_of_selects(void)
{
    bool master = !s_select_level[0], slave = !s_select_level[1];
    return !s_dual ? 'M' : master && slave ? 'B' : master ? 'M' : slave ? 'S' : '?';
}

/* One command as the log keeps it: its select side, its code and its bytes, or <data> for a frame's pixels. */
static void log_command(char letter, int command, const uint8_t *data, size_t length)
{
    if (command == EPD_COLOUR_DATA_START) {
        s_log_used += (size_t) snprintf(s_log + s_log_used, LOG_MAX - s_log_used, "%c:10 <data>; ", letter);
        return;
    }
    s_log_used += (size_t) snprintf(s_log + s_log_used, LOG_MAX - s_log_used, "%c:%02X", letter, command);
    for (size_t index = 0; index < length; index++) {
        s_log_used += (size_t) snprintf(s_log + s_log_used, LOG_MAX - s_log_used, " %02X", data[index]);
    }
    s_log_used += (size_t) snprintf(s_log + s_log_used, LOG_MAX - s_log_used, "; ");
}

/* BUSY_N low for a while after PON, DRF and POF; a UC8159 holds it low after a bare POF until the next reset. */
static void arm_busy(int command, size_t length)
{
    if (command == EPD_COLOUR_POWER_ON || command == EPD_COLOUR_REFRESH || command == EPD_COLOUR_POWER_OFF) {
        epd_stub_busy(BUSY_PIN, 0, epd_stub_now_ms + (command == EPD_COLOUR_REFRESH ? 30000 : 100));
    }
    if (s_uc8159 && command == EPD_COLOUR_POWER_OFF && !length) {
        epd_stub_busy(BUSY_PIN, 0, 0xffffffffu);
    }
}

static void on_tx(int command, const uint8_t *data, size_t length)
{
    char letter = side_of_selects();
    int side = letter == 'S' ? 2 : letter == 'M' ? 1 : 0;
    if (command >= 0) {
        s_in_data = command == EPD_COLOUR_DATA_START;
        s_frame_broken = false;
        log_command(letter, command, data, length);
        arm_busy(command, length);
        return;
    }
    expect(!s_frame_broken, "a data phase stays in one chip select frame");
    if (s_in_data && length) {
        if (!s_data_bytes[side]) {
            s_first_data[side] = data[0];
        }
        s_last_data[side] = data[length - 1];
        s_data_bytes[side] += (unsigned) length;
    }
}

static void clear_log(void)
{
    s_log[0] = '\0';
    s_log_used = 0;
    memset(s_data_bytes, 0, sizeof s_data_bytes);
}

/* The document's notation, "AA 49 55; 01 3F", a step for the master alone marked "M:", as this log writes it for `dual`. */
static void expected_log(const char *notation, bool dual, char *out, size_t size)
{
    size_t used = 0;
    out[0] = '\0';
    while (*notation) {
        while (*notation == ' ' || *notation == ';') {
            notation++;
        }
        if (!*notation) {
            break;
        }
        bool master_only = !strncmp(notation, "M:", 2);
        notation += master_only ? 2 : 0;
        const char *end = strchr(notation, ';');
        size_t length = end ? (size_t) (end - notation) : strlen(notation);
        if (dual && !master_only) {
            used += (size_t) snprintf(out + used, size - used, "B:%.*s; ", (int) length, notation);
        } else {
            used += (size_t) snprintf(out + used, size - used, "M:%.*s; ", (int) length, notation);
        }
        notation += length;
    }
}

static int s_done;
static void on_done(void *context)
{
    (void) context;
    s_done++;
}

static esp_lcd_panel_handle_t open_panel(const epd_colour_profile_t *profile)
{
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t config = {.controller = EPD_FOUR_BIT, .rst = RESET_PIN, .busy = BUSY_PIN, .width = profile->width,
                                 .height = profile->height, .profile = profile, .chip_selects = {MASTER_SELECT, SLAVE_SELECT}};
    s_dual = profile->dual;
    expect(epd_panel_new(PANEL_IO, &config, &panel) == ESP_OK, "epd_panel_new takes a colour profile");
    epd_panel_on_done(panel, on_done, NULL);
    return panel;
}

/* The init each board document cites, as that document writes it (boards/reference/boards/<id>.yaml cites the source). */
static const struct {
    const char *board, *controller, *init;
    int second_cs;
} DOCUMENTED[] = {
    {"seeed_reterminal_e1002", "ED2208",
     "AA 49 55 20 08 09 18; 01 3F 00 32 2A 0E 2A; 00 5F 69; 03 00 54 00 44; 05 40 1F 1F 2C; 06 6F 1F 16 25; 08 6F 1F 1F 22; 13 00 04;"
     "30 02; 41 00; 50 3F; 60 02 00; 61 03 20 01 E0; 82 1E; 84 01; 86 00; E3 2F; E0 00; E6 00", -1},
    {"seeed_ee04_73e6", "ED2208",
     "AA 49 55 20 08 09 18; 01 3F 00 32 2A 0E 2A; 00 5F 69; 03 00 54 00 44; 05 40 1F 1F 2C; 06 6F 1F 16 25; 08 6F 1F 1F 22; 13 00 04;"
     "30 02; 41 00; 50 3F; 60 02 00; 61 03 20 01 E0; 82 1E; 84 01; 86 00; E3 2F; E0 00; E6 00", -1},
    {"waveshare_photopainter_73", "ED2208",
     "AA 49 55 20 08 09 18; 01 3F; 00 5F 69; 03 00 54 00 44; 05 40 1F 1F 2C; 06 6F 1F 17 49; 08 6F 1F 1F 22; 30 03; 50 3F; 60 02 00;"
     "61 03 20 01 E0; 84 01; E3 2F", -1},
    {"waveshare_epaper_73f", "ED2208",
     "AA 49 55 20 08 09 18; 01 3F 00 32 2A 0E 2A; 00 5F 69; 03 00 54 00 44; 05 40 1F 1F 2C; 06 6F 1F 1F 22; 08 6F 1F 1F 22; 13 00 04;"
     "30 3C; 41 00; 50 3F; 60 02 00; 61 03 20 01 E0; 82 1E; 84 00; 86 00; E3 2F; E0 00; E6 00", -1},
    {"seeed_reterminal_e1004", "T133A01",
     "M:74 00 0C 0C D9 DD DD 15 15 55; F0 49 55 13 5D 05 10; 00 DF 69; 30 08; M:A5 44 54 00; 50 37; 60 03 03; 86 10; E3 22;"
     "61 04 B0 03 20; M:01 0F 00 28 2C 28 38; M:B6 07; M:06 E0 20; M:B7 01; M:05 E0 20; M:B0 01; M:B1 02", 2},
    {"seeed_ee02", "T133A01",
     "M:74 00 0C 0C D9 DD DD 15 15 55; F0 49 55 13 5D 05 10; 00 DF 69; 30 08; M:A5 44 54 00; 50 37; 60 03 03; 86 10; E3 22;"
     "61 04 B0 03 20; M:01 0F 00 28 2C 28 38; M:B6 07; M:06 E0 20; M:B7 01; M:05 E0 20; M:B0 01; M:B1 02", 41},
    {"paperlesspaper_openpaper_7", "ED2208",
     "AA 49 55 20 08 09 18; 01 3F 00 32 2A 0E 2A; 00 5F; 13 00 04; 30 02; 41 00; 50 3F; 60 02 00; 61 03 20 01 E0; 82 1E; 84 01; 86 00;"
     "E3 2F; E0 00; E6 00", -1},
    {"soldered_inkplate_6color", "UC8159",
     "00 EF 08; 01 37 00 05 05; 03 00; 06 C7 C7 1D; 41 00; 50 37; 60 20; 61 02 58 01 C0; E3 AA; 50 37", -1},
    {"gooddisplay_esp32_133c02", "T133A01",
     "M:74 C0 1C 1C CC CC CC 15 15 55; F0 49 55 13 5D 05 10; 00 DF 09; 50 F7; 60 03 03; 86 10; E3 22; E0 01; 61 04 B0 03 20;"
     "M:01 0F 00 28 2C 28 38; M:B6 07; M:06 E8 28; M:B7 01; M:05 E8 28; M:B0 01; M:B1 02", 17},
    {"soldered_inkplate_13spectra", "T133A01",
     "M:74 C0 1C 1C CC CC CC 15 15 55; F0 49 55 13 5D 05 10; 00 DF 6B; 30 08; 50 F7; 60 03 03; 86 10; E3 22; E0 01; 61 04 B0 03 20;"
     "M:01 0F 00 28 2C 28 38; M:B6 07; M:06 D8 18; M:B7 01; M:05 D8 18; M:B0 01; M:B1 02", 39},
    {"paperlesspaper_openpaper_l", "T133A01",
     "M:74 C0 1C 1C CC CC CC 15 15 55; F0 49 55 13 5D 05 10; 00 DF 69; 50 F7; 60 03 03; 86 10; E3 22; E0 01; 61 04 B0 03 20;"
     "M:01 0F 00 28 2C 28 38; M:B6 07; M:06 D8 18; M:B7 01; M:05 D8 18; M:B0 01; M:B1 02", 19},
    {"soldered_inkplate_6color_datasheet", "UC8159",
     "00 CF 08; 01 07 00 05 05; 03 00; 06 C7 C7 1D; 30 3C; 41 00; 50 37; 60 22; 61 02 58 01 C0", -1},
    {"waveshare_133e6", "T133A01",
     "M:74 C0 1C 1C CC CC CC 15 15 55; F0 49 55 13 5D 05 10; 00 DF 69; 50 F7; 60 03 03; 86 10; E3 22; E0 01; 61 04 B0 03 20;"
     "M:01 0F 00 28 2C 28 38; M:B6 07; M:06 E8 28; M:B7 01; M:05 E8 28; M:B0 01; M:B1 02", 3},
};

static void check_documented_inits(void)
{
    static char wanted[4096];
    for (size_t row = 0; row < sizeof DOCUMENTED / sizeof DOCUMENTED[0]; row++) {
        int second_cs;
        const epd_colour_profile_t *profile = epd_colour_profile(DOCUMENTED[row].board, DOCUMENTED[row].controller, &second_cs);
        expect(profile != NULL, DOCUMENTED[row].board);
        if (!profile) {
            continue;
        }
        expect(second_cs == DOCUMENTED[row].second_cs, "the board row's second chip select is its document's");
        esp_lcd_panel_handle_t panel = open_panel(profile);
        clear_log();
        panel->reset(panel);
        panel->init(panel);
        expected_log(DOCUMENTED[row].init, profile->dual, wanted, sizeof wanted);
        if (strcmp(s_log, wanted)) {
            fprintf(stderr, "%s init\n sent   %s\n wanted %s\n", DOCUMENTED[row].board, s_log, wanted);
            s_failures++;
        }
        printf("%s: %s, %s, %ux%u, %d MHz\n", DOCUMENTED[row].board, profile->name, profile->dual ? "two controllers" : "one controller",
               profile->width, profile->height, profile->clock_mhz);
        panel->del(panel);
    }
}

/* A frame of one ink on the left half and another on the right. */
static uint8_t *halves(int width, int height, epd_colour_ink_t left, epd_colour_ink_t right)
{
    size_t stride = (size_t) width / 2;
    uint8_t *frame = malloc(stride * (size_t) height);
    for (int line = 0; line < height; line++) {
        memset(frame + (size_t) line * stride, left << 4 | left, stride / 2);
        memset(frame + (size_t) line * stride + stride / 2, right << 4 | right, stride / 2);
    }
    return frame;
}

static void draw(esp_lcd_panel_handle_t panel, const epd_colour_profile_t *profile, const uint8_t *frame)
{
    int before = s_done;
    clear_log();
    panel->draw_bitmap(panel, 0, 0, profile->width, profile->height, frame);
    esp_task_wdt_reset();
    epd_stub_advance(40000);
    expect(s_done == before + 1, "a colour refresh is handed back once BUSY_N rises");
    expect(!epd_panel_busy(panel), "BUSY_N is idle when the frame is handed back");
}

static void check_two_controllers(void)
{
    int second_cs;
    const epd_colour_profile_t *profile = epd_colour_profile("seeed-reterminal-E1004", "T133A01", &second_cs);
    expect(profile && profile->dual && second_cs == 2, "a board id finds its row whatever its case and dashes");
    esp_lcd_panel_handle_t panel = open_panel(profile);
    panel->reset(panel);
    panel->init(panel);
    expect(epd_panel_inks(panel) == 0x3f, "Spectra 6 shows black, white, yellow, red, blue and green, no orange");
    expect(epd_panel_partials(panel) == 0, "a colour glass refreshes whole");
    uint8_t *frame = halves(profile->width, profile->height, EPD_COLOUR_RED, EPD_COLOUR_BLUE);
    draw(panel, profile, frame);
    expect(s_data_bytes[1] == 300u * 1600u && s_data_bytes[2] == 300u * 1600u, "each controller gets 300 bytes of every row");
    expect(s_first_data[1] == 0x33 && s_last_data[1] == 0x33, "the master's half is red, Spectra code 3");
    expect(s_first_data[2] == 0x55 && s_last_data[2] == 0x55, "the slave's half is blue, Spectra code 5");
    expect(!strcmp(s_log, "B:E0 01; M:10 <data>; S:10 <data>; B:04; B:12 00; B:02 00; "),
           "CCSET, each half's data, then PON, DRF and POF to both");
    printf("e1004 refresh: %s\n", s_log);
    panel->mirror(panel, true, true);   /* mounted upside down */
    draw(panel, profile, frame);
    expect(s_first_data[1] == 0x55 && s_first_data[2] == 0x33, "turned, the master's half shows the frame's right side");
    clear_log();
    panel->disp_on_off(panel, false);
    epd_stub_advance(500);
    expect(!strcmp(s_log, "B:02 00; B:07 A5; "), "sleep is POF, then deep sleep, on both");
    expect(s_select_level[0] && s_select_level[1], "both chip selects end high");
    int deleted = epd_stub_ios_deleted;
    panel->del(panel);
    expect(epd_stub_ios_deleted == deleted + 1, "the panel deletes its io without a chip select");
    free(frame);
}

static void check_one_controller(void)
{
    int second_cs;
    const epd_colour_profile_t *profile = epd_colour_profile("soldered_inkplate_6color", "SPD1656", &second_cs);
    expect(profile && !profile->dual && profile->bare && second_cs == -1, "the Inkplate 6COLOR takes the UC8159 table");
    esp_lcd_panel_handle_t panel = open_panel(profile);
    panel->reset(panel);
    panel->init(panel);
    expect(epd_panel_inks(panel) == 0x7f, "ACeP shows all seven inks");
    uint8_t *frame = halves(profile->width, profile->height, EPD_COLOUR_GREEN, EPD_COLOUR_ORANGE);
    frame[0] = EPD_COLOUR_BLACK << 4 | EPD_COLOUR_WHITE;
    draw(panel, profile, frame);
    expect(s_data_bytes[1] == 300u * 448u && s_data_bytes[2] == 0, "one controller takes the whole of every row");
    expect(s_first_data[1] == 0x01 && s_last_data[1] == 0x66, "ACeP codes: black 0, white 1, orange 6");
    expect(!strcmp(s_log, "M:61 02 58 01 C0; M:10 <data>; M:04; M:12; M:02; "), "TRES before the data, then a bare DRF and POF");
    printf("inkplate 6color refresh: %s\n", s_log);
    panel->mirror(panel, true, false);
    draw(panel, profile, frame);
    expect(s_first_data[1] == 0x66, "mirrored, a row starts from its right end");
    panel->del(panel);
    free(frame);
}

/* @req HW-251. Bring-up and one frame, byte for byte, as the reference drivers send them (licences: NOTICE; log notation of on_tx):
 * Seeed_GFX2 src/driver/epaper/Driver_ED2208.cpp and Driver_T133A01.cpp @81680a7 (MIT) for init, CCSET and PON/DRF/POF to both;
 * Waveshare e-Paper Arduino/epd7in3f/epd7in3f.cpp and epd5in65f/epd5in65f.cpp @d28b3c4c (MIT) for the per-frame PON, DRF 00, POF 00
 * (7.3") and the bare PON, DRF, POF of a UC8159; Soldered Inkplate src/boards/Inkplate6COLOR/Inkplate6COLORDriver.cpp @a2d19fc
 * (LGPL-3.0) for the 6COLOR's init and TRES before DTM. Seeed sends PON last in its init; here it goes per frame as Waveshare's.
 * soldered_inkplate_6color_datasheet's init is epd_colour.c's own. */
static const struct {
    const char *board, *controller, *sequence;
} REFERENCE[] = {
    {"seeed_reterminal_e1002", "ED2208",
     "M:AA 49 55 20 08 09 18; M:01 3F 00 32 2A 0E 2A; M:00 5F 69; M:03 00 54 00 44; M:05 40 1F 1F 2C; M:06 6F 1F 16 25; "
     "M:08 6F 1F 1F 22; M:13 00 04; M:30 02; M:41 00; M:50 3F; M:60 02 00; M:61 03 20 01 E0; M:82 1E; M:84 01; M:86 00; M:E3 2F; "
     "M:E0 00; M:E6 00; M:10 <data>; M:04; M:12 00; M:02 00; "},
    {"waveshare_epaper_73f", "ED2208",
     "M:AA 49 55 20 08 09 18; M:01 3F 00 32 2A 0E 2A; M:00 5F 69; M:03 00 54 00 44; M:05 40 1F 1F 2C; M:06 6F 1F 1F 22; "
     "M:08 6F 1F 1F 22; M:13 00 04; M:30 3C; M:41 00; M:50 3F; M:60 02 00; M:61 03 20 01 E0; M:82 1E; M:84 00; M:86 00; M:E3 2F; "
     "M:E0 00; M:E6 00; M:10 <data>; M:04; M:12 00; M:02 00; "},
    {"seeed_reterminal_e1004", "T133A01",
     "M:74 00 0C 0C D9 DD DD 15 15 55; B:F0 49 55 13 5D 05 10; B:00 DF 69; B:30 08; M:A5 44 54 00; B:50 37; B:60 03 03; B:86 10; "
     "B:E3 22; B:61 04 B0 03 20; M:01 0F 00 28 2C 28 38; M:B6 07; M:06 E0 20; M:B7 01; M:05 E0 20; M:B0 01; M:B1 02; "
     "B:E0 01; M:10 <data>; S:10 <data>; B:04; B:12 00; B:02 00; "},
    {"soldered_inkplate_6color", "SPD1656",
     "M:00 EF 08; M:01 37 00 05 05; M:03 00; M:06 C7 C7 1D; M:41 00; M:50 37; M:60 20; M:61 02 58 01 C0; M:E3 AA; M:50 37; "
     "M:61 02 58 01 C0; M:10 <data>; M:04; M:12; M:02; "},
    {"soldered_inkplate_6color_datasheet", "SPD1656",
     "M:00 CF 08; M:01 07 00 05 05; M:03 00; M:06 C7 C7 1D; M:30 3C; M:41 00; M:50 37; M:60 22; M:61 02 58 01 C0; "
     "M:10 <data>; M:04; M:12; M:02; "},
};

/* One start and one frame, logged from a clear log. */
static void start_and_draw(esp_lcd_panel_handle_t panel, const epd_colour_profile_t *profile, const uint8_t *frame)
{
    clear_log();
    panel->reset(panel);
    panel->init(panel);
    panel->draw_bitmap(panel, 0, 0, profile->width, profile->height, frame);
    esp_task_wdt_reset();
    epd_stub_advance(40000);
}

static void check_reference_sequences(void)
{
    for (size_t row = 0; row < sizeof REFERENCE / sizeof REFERENCE[0]; row++) {
        int second_cs;
        const epd_colour_profile_t *profile = epd_colour_profile(REFERENCE[row].board, REFERENCE[row].controller, &second_cs);
        expect(profile != NULL, REFERENCE[row].board);
        if (!profile) {
            continue;
        }
        esp_lcd_panel_handle_t panel = open_panel(profile);
        uint8_t *frame = halves(profile->width, profile->height, EPD_COLOUR_WHITE, EPD_COLOUR_BLACK);
        start_and_draw(panel, profile, frame);
        if (strcmp(s_log, REFERENCE[row].sequence)) {
            fprintf(stderr, "%s against its reference drivers\n sent   %s\n wanted %s\n", REFERENCE[row].board, s_log, REFERENCE[row].sequence);
            s_failures++;
        }
        panel->del(panel);
        free(frame);
    }
}

/* @req HW-251. A UC8159 holds BUSY_N low after POF (Waveshare epd5in65f waits for it low, then resets): the
 * next frame must not wait for it high. */
static void check_uc8159_after_power_off(void)
{
    int second_cs;
    const epd_colour_profile_t *profile = epd_colour_profile("soldered_inkplate_6color", "SPD1656", &second_cs);
    s_uc8159 = true;
    esp_lcd_panel_handle_t panel = open_panel(profile);
    panel->reset(panel);
    panel->init(panel);
    uint8_t *frame = halves(profile->width, profile->height, EPD_COLOUR_RED, EPD_COLOUR_YELLOW);
    draw(panel, profile, frame);
    unsigned started = epd_stub_now_ms;
    clear_log();
    panel->draw_bitmap(panel, 0, 0, profile->width, profile->height, frame);
    expect(epd_stub_now_ms - started < 1000, "the next UC8159 frame starts at once, not after BUSY_N's cap");
    expect(!strncmp(s_log, "M:00 EF 08;", 11), "the next UC8159 frame resets and inits first, as Inkplate 6COLOR does");
    esp_task_wdt_reset();
    epd_stub_advance(40000);
    clear_log();
    started = epd_stub_now_ms;
    panel->disp_on_off(panel, false);
    expect(epd_stub_now_ms - started < 1000, "a UC8159 goes to sleep without waiting for BUSY_N high");
    panel->del(panel);
    free(frame);
    s_uc8159 = false;
}

static void check_refusals(void)
{
    int second_cs;
    expect(!epd_colour_profile("unknown_board", "T133A01", &second_cs), "two controllers without a board row are refused");
    expect(!epd_colour_profile("seeed_reterminal_e1002", "UC8179", &second_cs), "UC8179 is not a colour family");
    const epd_colour_profile_t *standard = epd_colour_profile(NULL, "ED2208", &second_cs);
    expect(standard && !strcmp(standard->name, "ed2208 (Seeed)"), "ED2208 alone takes Seeed's table");
    expect(epd_colour_profile("paperlesspaper_openpaper_7_datasheet", "ED2208", &second_cs) == standard, "OpenPaper 7's second choice is that table");
    expect(epd_colour_profile("paperlesspaper_openpaper_7", "ED2208", &second_cs) != standard, "its first choice is its vendor's");
    expect(epd_colour_profile("seeed_reterminal_e1004", "ED2208", &second_cs) == standard,
           "a two-controller row does not lend its table to a one-controller name");
    esp_lcd_panel_handle_t panel = NULL;
    epd_panel_config_t wrong_size = {.controller = EPD_FOUR_BIT, .rst = RESET_PIN, .busy = BUSY_PIN, .width = 400, .height = 300,
                                     .profile = standard};
    expect(epd_panel_new(PANEL_IO, &wrong_size, &panel) != ESP_OK, "a table for 800x480 glass is refused on 400x300");
    const epd_colour_profile_t *dual = epd_colour_profile("seeed_ee02", "T133A01", &second_cs);
    epd_panel_config_t one_select = {.controller = EPD_FOUR_BIT, .rst = RESET_PIN, .busy = BUSY_PIN, .width = 1200, .height = 1600,
                                     .profile = dual, .chip_selects = {MASTER_SELECT, -1}};
    expect(epd_panel_new(PANEL_IO, &one_select, &panel) != ESP_OK, "two controllers need two chip selects");
}

/* One line a board: its id and everything its glass is sent for a start and one frame; test_board_io.py holds each to a recorded digest. */
static void print_sequences(void)
{
    for (size_t row = 0; row < sizeof DOCUMENTED / sizeof DOCUMENTED[0]; row++) {
        int second_cs;
        const epd_colour_profile_t *profile = epd_colour_profile(DOCUMENTED[row].board, DOCUMENTED[row].controller, &second_cs);
        if (!profile) {
            printf("%s none\n", DOCUMENTED[row].board);
            continue;
        }
        esp_lcd_panel_handle_t panel = open_panel(profile);
        uint8_t *frame = halves(profile->width, profile->height, EPD_COLOUR_WHITE, EPD_COLOUR_BLACK);
        start_and_draw(panel, profile, frame);
        printf("%s %d %s\n", DOCUMENTED[row].board, second_cs, s_log);
        panel->del(panel);
        free(frame);
    }
}

int main(int argc, char **argv)
{
    epd_stub_on_tx = on_tx;
    epd_stub_on_gpio = on_gpio;
    if (argc > 1 && !strcmp(argv[1], "sequences")) {
        print_sequences();
        return 0;
    }
    check_documented_inits();
    check_two_controllers();
    check_one_controller();
    check_refusals();
    check_reference_sequences();
    check_uc8159_after_power_off();
    if (s_failures) {
        fprintf(stderr, "%d failures\n", s_failures);
        return 1;
    }
    printf("epd colour: all checks passed\n");
    return 0;
}
