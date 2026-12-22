/* @req HW-248. epd_parallel.c and epd_waveform.h on the host: the grey lookup against FastEPD's own formula, the rows each pass
 * puts on the bus, the gate and latch lines around them, the supply order, the i80 settings each board's data makes, and a
 * stuck transfer or a failed supply ending the refresh with every supply off. Host tier: nothing here ran on glass. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_display.h"
#include "epd_parallel.h"
#include "epd_stub.h"
#include "epd_waveform.h"
#include "esp_lcd_panel_interface.h"

static int failures;
#define CHECK(condition, ...) do { if (!(condition)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
                                   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* ---- the fake bus: what epd_parallel.c opened, and every row it sent ---- */

static board_io_i80_bus_t s_bus;
static int s_bus_data[16];
static esp_lcd_panel_io_i80_config_t s_io;
static int s_io_opens, s_io_closes, s_bus_closes;
static int s_stuck_after = -1;   /* the transfer that never ends, -1 none */

#define MAX_ROWS 64
#define MAX_FRAMES 40
static int s_rows_sent, s_frames_seen, s_row_command;
static size_t s_row_bytes;
static uint8_t s_first_rows[MAX_FRAMES][512];   /* each frame's first row, per gate start */
static uint8_t s_frame_rows[MAX_FRAMES][MAX_ROWS][512];

/* gpio events in order: pin * 2 + level */
static int s_events[200000], s_event_count;
static int s_gate_clock = -1, s_start_vertical = -1, s_rows_in_frame;

esp_err_t board_io_i80_bus_open(const board_io_i80_bus_t *config, esp_lcd_i80_bus_handle_t *bus)
{
    s_bus = *config;
    memcpy(s_bus_data, config->data, sizeof(int) * (size_t) config->data_width);
    *bus = (esp_lcd_i80_bus_handle_t) &s_bus;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_i80(esp_lcd_i80_bus_handle_t bus, const esp_lcd_panel_io_i80_config_t *config, esp_lcd_panel_io_handle_t *out)
{
    (void) bus;
    s_io = *config;
    s_io_opens++;
    *out = (esp_lcd_panel_io_handle_t) &s_io;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    (void) io;
    s_io_closes++;
    return ESP_OK;
}

esp_err_t esp_lcd_del_i80_bus(esp_lcd_i80_bus_handle_t bus)
{
    (void) bus;
    s_bus_closes++;
    return ESP_OK;
}

static void on_gpio(int pin, int level)
{
    if (s_event_count < (int) (sizeof s_events / sizeof s_events[0])) {
        s_events[s_event_count++] = pin * 2 + level;
    }
    if (pin == s_start_vertical && level == 0) {   /* SPV low: a gate start, so a new frame */
        s_frames_seen++;
        s_rows_in_frame = 0;
    }
}

static void on_color(int command, const void *color, size_t length)
{
    s_row_command = command;
    s_row_bytes = length;
    int frame = s_frames_seen - 1;
    if (frame >= 0 && frame < MAX_FRAMES && s_rows_in_frame < MAX_ROWS && length <= 512) {
        memcpy(s_frame_rows[frame][s_rows_in_frame], color, length);
        if (s_rows_in_frame == 0) {
            memcpy(s_first_rows[frame], color, length);
        }
    }
    s_rows_in_frame++;
    if (s_rows_sent++ == s_stuck_after) {
        return;   /* the transfer never ends: no done callback */
    }
    s_io.on_color_trans_done((esp_lcd_panel_io_handle_t) &s_io, NULL, s_io.user_ctx);
}

static void reset_world(int gate_clock, int start_vertical)
{
    memset(&s_bus, 0, sizeof s_bus);
    memset(&s_io, 0, sizeof s_io);
    s_io_opens = s_io_closes = s_bus_closes = s_rows_sent = s_frames_seen = s_event_count = s_rows_in_frame = 0;
    s_row_bytes = 0;
    s_stuck_after = -1;
    s_gate_clock = gate_clock;
    s_start_vertical = start_vertical;
    epd_stub_on_gpio = on_gpio;
    epd_stub_on_color = on_color;
}

/* The index of the first event (pin, level), or -1. */
static int first_event(int pin, int level)
{
    for (int index = 0; index < s_event_count; index++) {
        if (s_events[index] == pin * 2 + level) {
            return index;
        }
    }
    return -1;
}

static int last_event(int pin, int level)
{
    for (int index = s_event_count - 1; index >= 0; index--) {
        if (s_events[index] == pin * 2 + level) {
            return index;
        }
    }
    return -1;
}

static int last_level(int pin)
{
    for (int index = s_event_count - 1; index >= 0; index--) {
        if (s_events[index] / 2 == pin) {
            return s_events[index] % 2;
        }
    }
    return -1;
}

/* ---- the waveform against FastEPD's formula ---- */

/* FastEPD d0abaf07 bbepSetCustomMatrix's table, as it writes it: pGrayLower/pGrayUpper for one pass. */
static void fastepd_tables(const uint8_t *matrix, int passes, int pass, bool mirror, uint8_t *lower, uint8_t *upper)
{
    for (int index = 0; index < 256; index++) {
        if (mirror) {
            lower[index] = (uint8_t) ((matrix[((index & 0xf) * passes) + pass] << 2) | (matrix[((index >> 4) * passes) + pass]));
        } else {
            lower[index] = (uint8_t) ((matrix[((index >> 4) * passes) + pass] << 2) | (matrix[((index & 0xf) * passes) + pass]));
        }
        upper[index] = (uint8_t) (lower[index] << 4);
    }
}

static void check_tables(const uint8_t *matrix, int passes, const char *name)
{
    for (int mirror = 0; mirror < 2; mirror++) {
        for (int pass = 0; pass < passes; pass++) {
            uint8_t lower[256], upper[256];
            epd_waveform_pass_t table;
            fastepd_tables(matrix, passes, pass, mirror, lower, upper);
            epd_waveform_pass(matrix, passes, pass, mirror, &table);
            CHECK(!memcmp(lower, table.low, 256) && !memcmp(upper, table.high, 256), "%s pass %d mirror %d: the lookup is not FastEPD's", name,
                  pass, mirror);
        }
    }
}

/* The code of pixel `column` of a row of greys in `pass`, read straight off the matrix. */
static int expected_code(const uint8_t *matrix, int passes, int pass, const uint8_t *greys, int column)
{
    int grey = column % 2 ? greys[column / 2] & 15 : greys[column / 2] >> 4;
    return matrix[grey * passes + pass] & 3;
}

/* The code the bus carries for pixel `column` (first pixel in the top bits); mirror_x puts the last pixel first. */
static int sent_code(const uint8_t *row, int width, bool mirror_x, int column)
{
    int position = mirror_x ? width - 1 - column : column;
    return row[position / 4] >> (6 - 2 * (position % 4)) & 3;
}

static void check_rows(void)
{
    enum { WIDTH = 24 };
    uint8_t greys[WIDTH / 2], codes[WIDTH / 4];
    for (int index = 0; index < WIDTH / 2; index++) {
        greys[index] = (uint8_t) (index * 37 + 11);
    }
    for (int mirror = 0; mirror < 2; mirror++) {
        for (int pass = 0; pass < 8; pass++) {
            epd_waveform_pass_t table;
            epd_waveform_pass(EPD_WAVEFORM_COMPACT, 8, pass, mirror, &table);
            epd_waveform_row(&table, greys, WIDTH, mirror, codes);
            for (int column = 0; column < WIDTH; column++) {
                CHECK(sent_code(codes, WIDTH, mirror, column) == expected_code(EPD_WAVEFORM_COMPACT, 8, pass, greys, column),
                      "pass %d mirror %d pixel %d carries the wrong code", pass, mirror, column);
            }
        }
    }
}

/* ---- the driver ---- */

enum { W = 32, H = 6 };

static epd_parallel_config_t papers3_like(void)
{
    /* The PaperS3's lines (M5Stack schematic V1.0, M5GFX): D0-D7, XCL 16, XSTL 13, XLE 15, CKV 18, SPV 17, enables 45 then 46. */
    return (epd_parallel_config_t) {
        .width = W, .height = H, .bus_width = 8, .data = {6, 14, 7, 12, 9, 11, 8, 10}, .clock = 16, .data_command = 47,
        .start_horizontal = 13, .latch = 15, .gate_clock = 18, .start_vertical = 17, .pclk_hz = 16000000, .line_padding_clocks = 8,
        .matrix = EPD_WAVEFORM_COMPACT, .passes = 8, .enable = {45, 46}, .enables = 2,
    };
}

static esp_lcd_panel_handle_t open_panel(const epd_parallel_config_t *config)
{
    esp_lcd_panel_handle_t panel = NULL;
    CHECK(epd_parallel_new(config, &panel) == ESP_OK && panel, "a usable config opens");
    if (panel) {
        CHECK(panel->init(panel) == ESP_OK, "init");
    }
    return panel;
}

static uint8_t s_frame[W / 2 * H];

/* A fresh frame of greys, and the counters of what the next draw sends. */
static void fill_frame(void)
{
    s_frames_seen = s_rows_in_frame = s_rows_sent = s_event_count = 0;
    for (size_t index = 0; index < sizeof s_frame; index++) {
        s_frame[index] = (uint8_t) (index * 29 + 7);
    }
}

/* Each grey pass's rows carry the codes the matrix gives each pixel, read through sent_code; the count that differs. */
static int wrong_grey_codes(const uint8_t *matrix, int first_frame, bool mirror_x)
{
    int wrong = 0;
    for (int pass = 0; pass < 8; pass++) {
        for (int row = 0; row < H; row++) {
            for (int column = 0; column < W; column++) {
                wrong += sent_code(s_frame_rows[first_frame + pass][row], W, mirror_x, column)
                         != expected_code(matrix, 8, pass, s_frame + row * (W / 2), column);
            }
        }
    }
    return wrong;
}

static int count_events(int pin, int level)
{
    int count = 0;
    for (int index = 0; index < s_event_count; index++) {
        count += s_events[index] == pin * 2 + level;
    }
    return count;
}

static void check_papers3_supplies(void)
{
    int power_on = first_event(46, 1), first_gate = first_event(17, 0);
    CHECK(first_event(45, 1) >= 0 && first_event(45, 1) < power_on && power_on < first_event(17, 1) && first_event(17, 1) < first_gate,
          "the supplies rise 45 then 46, then SPV, before the first gate start");
    CHECK(last_event(46, 0) < last_event(45, 0) && last_event(46, 0) > last_event(18, 1), "the supplies fall 46 then 45 after the last row");
    CHECK(last_level(45) == 0 && last_level(46) == 0 && last_level(17) == 0, "every supply and SPV end low");
}

static void check_papers3(void)
{
    reset_world(18, 17);
    epd_parallel_config_t config = papers3_like();
    esp_lcd_panel_handle_t panel = open_panel(&config);
    if (!panel) {
        return;
    }
    CHECK(s_bus.wr == 16 && s_bus.dc == 47 && s_bus.data_width == 8 && !memcmp(s_bus_data, config.data, 8 * sizeof(int)),
          "bus: wr %d dc %d width %d", s_bus.wr, s_bus.dc, s_bus.data_width);
    CHECK(s_io.cs_gpio_num == 13 && s_io.pclk_hz == 16000000 && s_io.lcd_cmd_bits == 0 && s_io.dc_levels.dc_data_level == 1,
          "io: cs %d pclk %u cmd bits %d", s_io.cs_gpio_num, (unsigned) s_io.pclk_hz, s_io.lcd_cmd_bits);
    fill_frame();
    CHECK(panel->draw_bitmap(panel, 0, 0, W, H, s_frame) == ESP_OK, "a whole frame draws");
    int frames = 8 + 8 + 1 + 8 + 1;
    CHECK(s_rows_sent == H * frames, "%d rows sent, expected %d", s_rows_sent, H * frames);
    CHECK(s_frames_seen == frames + 1, "%d SPV falls, expected a gate start per frame and the one at power off", s_frames_seen);
    CHECK(s_row_bytes == W / 4 + 8 && s_row_command == -1, "a row is %zu bytes with command %d", s_row_bytes, s_row_command);
    CHECK(s_first_rows[0][0] == EPD_WAVEFORM_DARKEN && s_first_rows[8][0] == EPD_WAVEFORM_LIGHTEN && s_first_rows[16][0] == EPD_WAVEFORM_NEUTRAL
          && s_first_rows[frames - 1][0] == EPD_WAVEFORM_NEUTRAL, "the clear frames darken, lighten, then rest");
    int wrong = wrong_grey_codes(EPD_WAVEFORM_COMPACT, 17, false);
    CHECK(!wrong, "%d grey codes differ from the matrix", wrong);
    check_papers3_supplies();
    CHECK(count_events(15, 1) == (H - 1) * frames, "%d latch pulses, expected one before each row but a frame's first", count_events(15, 1));
    CHECK(panel->draw_bitmap(panel, 0, 0, W / 2, H, s_frame) == ESP_ERR_INVALID_ARG, "a window is refused");
    CHECK(panel->del(panel) == ESP_OK && s_io_closes == 1 && s_bus_closes == 1, "del closes the io and the bus");
}

static void check_sixteen_bit_mirrored(void)
{
    /* The TRMNL X's bus as its vendor firmware pins FastEPD: 16 bits, SPH 41 on D/C with the clock fix, 44 bytes of padding. */
    reset_world(45, 48);
    epd_parallel_config_t config = {
        .width = W, .height = H, .bus_width = 16, .data = {8, 18, 17, 16, 15, 7, 6, 5, 47, 21, 14, 13, 12, 11, 10, 9}, .clock = 4,
        .data_command = 46, .start_horizontal = 41, .latch = 42, .gate_clock = 45, .start_vertical = 48, .pclk_hz = 26666666,
        .line_padding_clocks = 22, .mirror_x = true, .clock_fix = true,
    };
    esp_lcd_panel_handle_t panel = open_panel(&config);
    if (!panel) {
        return;
    }
    CHECK(s_bus.dc == 41 && s_bus.data_width == 16 && s_io.cs_gpio_num == -1 && s_io.lcd_cmd_bits == 16, "clock fix: dc %d cs %d cmd bits %d",
          s_bus.dc, s_io.cs_gpio_num, s_io.lcd_cmd_bits);
    CHECK(s_io.dc_levels.dc_idle_level == 1 && s_io.dc_levels.dc_cmd_level == 1 && s_io.dc_levels.dc_data_level == 0,
          "clock fix: D/C idles and commands high, data low");
    fill_frame();
    CHECK(panel->draw_bitmap(panel, 0, 0, W, H, s_frame) == ESP_OK, "draws");
    CHECK(s_row_bytes == W / 4 + 44 && s_row_command == 0, "a row is %zu bytes with command %d", s_row_bytes, s_row_command);
    int wrong = wrong_grey_codes(EPD_WAVEFORM_GREY, 17, true);
    CHECK(!wrong, "mirror x: %d codes differ", wrong);
    panel->del(panel);
}

static int s_line_calls[2], s_power_calls[2];
static esp_err_t s_power_answer;

static esp_err_t line_part(void *context, epd_parallel_line_t line, int level)
{
    (void) context;
    s_line_calls[line] += level;
    if (line == EPD_PARALLEL_LINE_START_VERTICAL && level == 0) {
        s_frames_seen++;
        s_rows_in_frame = 0;
    }
    return ESP_OK;
}

static esp_err_t power_part(void *context, bool on)
{
    (void) context;
    s_power_calls[on]++;
    return on ? s_power_answer : ESP_OK;
}

static void check_parts_and_mirror_y(void)
{
    reset_world(18, -1);
    epd_parallel_config_t config = papers3_like();
    config.start_vertical = -1;
    config.latch = -1;
    config.mirror_y = true;
    config.line = line_part;
    config.power = power_part;
    config.enables = 0;
    memset(s_line_calls, 0, sizeof s_line_calls);
    memset(s_power_calls, 0, sizeof s_power_calls);
    s_power_answer = ESP_OK;
    esp_lcd_panel_handle_t panel = open_panel(&config);
    if (!panel) {
        return;
    }
    fill_frame();
    CHECK(panel->draw_bitmap(panel, 0, 0, W, H, s_frame) == ESP_OK, "draws through the parts");
    CHECK(s_power_calls[1] == 1 && s_power_calls[0] == 1, "the supply part is called on once and off once");
    CHECK(s_line_calls[EPD_PARALLEL_LINE_LATCH] == (H - 1) * 26, "%d latches through the part", s_line_calls[EPD_PARALLEL_LINE_LATCH]);
    int wrong = 0;
    for (int column = 0; column < W; column++) {
        wrong += sent_code(s_frame_rows[17][0], W, false, column) != expected_code(EPD_WAVEFORM_COMPACT, 8, 0, s_frame + (H - 1) * (W / 2), column);
    }
    CHECK(!wrong, "mirror y: the first row on the bus is not the frame's last");

    reset_world(18, -1);
    memset(s_power_calls, 0, sizeof s_power_calls);
    s_power_answer = ESP_ERR_TIMEOUT;   /* a PMIC whose power-good never came */
    CHECK(panel->draw_bitmap(panel, 0, 0, W, H, s_frame) == ESP_ERR_TIMEOUT && s_rows_sent == 0 && s_power_calls[0] == 1,
          "a failed supply sends no row and turns the supplies off: %d rows", s_rows_sent);
    panel->del(panel);
}

static void check_stuck_transfer(void)
{
    reset_world(18, 17);
    epd_parallel_config_t config = papers3_like();
    esp_lcd_panel_handle_t panel = open_panel(&config);
    if (!panel) {
        return;
    }
    s_stuck_after = 3;
    fill_frame();
    CHECK(panel->draw_bitmap(panel, 0, 0, W, H, s_frame) == ESP_ERR_TIMEOUT, "a transfer that never ends stops the refresh");
    CHECK(s_rows_sent == 4 && last_level(45) == 0 && last_level(46) == 0, "%d rows, then the supplies off", s_rows_sent);
    panel->del(panel);
}

static void check_slow_start(void)
{
    reset_world(18, 17);
    epd_parallel_config_t config = papers3_like();
    config.slow_start_horizontal = true;
    esp_lcd_panel_handle_t panel = open_panel(&config);
    if (!panel) {
        return;
    }
    CHECK(s_io.cs_gpio_num == -1, "slow SPH takes the chip select off the bus");
    fill_frame();
    panel->draw_bitmap(panel, 0, 0, W, H, s_frame);
    int lows = count_events(13, 0), highs = count_events(13, 1);
    CHECK(lows == s_rows_sent && highs == s_rows_sent + 1, "SPH low before each row (%d) and high after it (%d), rows %d", lows, highs, s_rows_sent);
    panel->del(panel);
}

static void check_refusals(void)
{
    epd_parallel_config_t base = papers3_like(), config;
    esp_lcd_panel_handle_t panel = NULL;
    config = base;
    config.bus_width = 12;
    CHECK(epd_parallel_new(&config, &panel) == ESP_ERR_INVALID_ARG, "a 12-bit bus is refused");
    config = base;
    config.width = 30;
    CHECK(epd_parallel_new(&config, &panel) == ESP_ERR_INVALID_ARG, "a width not a multiple of 4 is refused");
    config = base;
    config.latch = -1;
    CHECK(epd_parallel_new(&config, &panel) == ESP_ERR_INVALID_ARG, "a latch on no GPIO and no part is refused");
    config = base;
    config.data_command = -1;
    CHECK(epd_parallel_new(&config, &panel) == ESP_ERR_INVALID_ARG, "no D/C line without the clock fix is refused");
    config = base;
    config.passes = 0;
    CHECK(epd_parallel_new(&config, &panel) == ESP_ERR_INVALID_ARG, "a matrix without its pass count is refused");
    config = base;
    config.enables = EPD_PARALLEL_ENABLES + 1;
    CHECK(epd_parallel_new(&config, &panel) == ESP_ERR_INVALID_ARG, "more enables than the table holds are refused");
}

int main(void)
{
    check_tables(EPD_WAVEFORM_GREY, 8, "grey");
    check_tables(EPD_WAVEFORM_COMPACT, 8, "compact");
    uint8_t long_matrix[16 * 19];   /* a 19-pass matrix, as FastEPD's 13.3 inch one is */
    for (size_t index = 0; index < sizeof long_matrix; index++) {
        long_matrix[index] = (uint8_t) ((index * 7 + 3) % 3);
    }
    check_tables(long_matrix, 19, "19 passes");
    check_rows();
    check_papers3();
    check_sixteen_bit_mirrored();
    check_parts_and_mirror_y();
    check_stuck_transfer();
    check_slow_start();
    check_refusals();
    printf("epd_parallel: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
