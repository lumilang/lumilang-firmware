/* @req HW-97 @req HW-23 @req HW-46. epd_panel.c as the panel drives it, on a fake io, clock, timer and BUSY pin: the trace of
 * every command with its bytes, GPIO write and settle time. epd.trace beside it is that trace before the driver moved
 * into board_io; the refresh cadence, the BUSY polarity and the BUSY cap are asserted here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_panel.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"
#include "esp_task_wdt.h"

#define BUSY_PIN 6
#define RESET_PIN 5
#define SSD1683_REFRESH_MS 2000
#define UC8179_REFRESH_MS 3500

static int s_failures;
static epd_controller_t s_controller;
static int s_done_count;
static unsigned s_done_ms;
static bool s_stuck;   /* BUSY never falls: the commands no longer re-arm it */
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
    if (s_open_line[0]) {
        printf("%s bytes=%u fnv=%08x\n", s_open_line, s_open_bytes, s_open_hash);
        s_open_line[0] = '\0';
    }
}

static unsigned hash_bytes(unsigned hash, const uint8_t *data, size_t length)
{
    for (size_t index = 0; data && index < length; index++) {
        hash = (hash ^ data[index]) * 16777619u;
    }
    return hash;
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
    if (s_stuck) {
        return;
    }
    /* The settle times are the datasheets' orders of magnitude; the driver only has to wait on the level. */
    if (s_controller == EPD_SSD1683 && (command == 0x12 || command == 0x20)) {
        epd_stub_busy(BUSY_PIN, 1, epd_stub_now_ms + (command == 0x12 ? 10 : SSD1683_REFRESH_MS));
    } else if (s_controller == EPD_UC8179 && (command == 0x04 || command == 0x12 || command == 0x02)) {
        epd_stub_busy(BUSY_PIN, 0, epd_stub_now_ms + (command == 0x04 ? 40 : command == 0x12 ? UC8179_REFRESH_MS : 150));
    }
}

static void on_gpio(int pin, int level)
{
    flush_line();
    printf("t=%u gpio %d=%d\n", epd_stub_now_ms, pin, level);
}

static void on_done(void *context)
{
    (void) context;
    flush_line();
    printf("t=%u done\n", epd_stub_now_ms);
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
    printf("-- %s\n", label);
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
    epd_stub_busy(BUSY_PIN, controller == EPD_SSD1683 ? 1 : 0, 0xffffffffu);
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

int main(void)
{
    epd_stub_on_tx = on_tx;
    epd_stub_on_gpio = on_gpio;
    run_controller(EPD_SSD1683, 400, 300, false, "ssd1683");
    run_controller(EPD_UC8179, 800, 480, false, "uc8179");
#if PANEL_EPD_COLOUR
    run_controller(EPD_SSD1683, 400, 300, true, "ssd1683");
#endif
    expect(epd_stub_unfed_peak_ms < 30000, "no wait on the display task outlasts the display watchdog without a feed");
    return s_failures ? 1 : 0;
}
