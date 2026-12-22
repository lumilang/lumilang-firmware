/* @req HW-97 @req HW-23 @req HW-46 @req HW-133. epd_panel.c as the panel drives it, on a fake io, clock, timer and BUSY
 * pin: the trace of every command with its bytes, GPIO write and settle time. epd.trace beside it is that trace before the
 * driver moved into board_io; the refresh cadence, the BUSY polarity and the BUSY cap are asserted here, and, printing
 * nothing, the bring-up check's verdicts on live, silent, unpowered and stuck panels. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_check.h"
#include "epd_panel.h"
#include "epd_ssd1683.h"
#include "epd_ssd2677.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"
#include "esp_task_wdt.h"

#define BUSY_PIN 6
#define RESET_PIN 5
#define SSD1683_REFRESH_MS 2000
#define UC8179_REFRESH_MS 3500
#define SSD2677_REFRESH_MS 3000
#define SSD2677_TEMPERATURE 24

static int s_failures;
static epd_controller_t s_controller;
static int s_chip_id;   /* what an EPD_SSD1677 row's controller answers to 0x70 */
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
    } else if (s_controller == EPD_UC8179 && (command == 0x04 || command == 0x12 || command == 0x02)) {
        epd_stub_busy(BUSY_PIN, 0, epd_stub_now_ms + (command == 0x04 ? 40 : command == 0x12 ? UC8179_REFRESH_MS : 150));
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
    s_open_bytes += (unsigned) length;
    s_open_hash = hash_bytes(s_open_hash, data, length);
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
    epd_panel_config_t config = {.controller = controller, .rst = RESET_PIN, .busy = BUSY_PIN, .width = width, .height = height};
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
    expect(epd_stub_unfed_peak_ms < 30000, "no wait on the display task outlasts the display watchdog without a feed");
    check_verdicts();
    check_ssd1677_bytes();
    check_ssd2677_bytes();
    s_quiet = true;
    check_live_panels();
    check_failing_panels();
    check_late_notice();
    s_quiet = false;
    return s_failures ? 1 : 0;
}
