/* @req HW-283. board_io_rgb666.c on the fake io: every RGB565 value against the formula, then what a flush puts on the wire read back into a
 * frame. Nothing here ran on a display. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_rgb666.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"

#define SIDE 512
#define GAP_X 3
#define GAP_Y 5
static uint8_t s_frame[SIDE][SIDE][3];
static uint8_t s_hits[SIDE][SIDE];
static int s_column[2], s_row[2], s_colour_calls, s_param_writes_after_colour, s_failures;
static const uint8_t *s_queued;
static uint8_t s_queued_copy[BOARD_IO_RGB666_SLICE_PIXELS * 3];
static size_t s_queued_length;
static char s_inner[64];

#define EXPECT(ok, ...) do { if (!(ok)) { if (s_failures++ < 10) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

static void land(const uint8_t *data, size_t length)
{
    int width = s_column[1] - s_column[0] + 1, height = s_row[1] - s_row[0] + 1;
    EXPECT(length == (size_t) width * (size_t) height * 3, "%zu bytes for a %dx%d window", length, width, height);
    for (size_t index = 0; index < length / 3; index++) {
        int x = s_column[0] + (int) (index % (size_t) width), y = s_row[0] + (int) (index / (size_t) width);
        if (x < SIDE && y < SIDE) {
            memcpy(s_frame[y][x], data + index * 3, 3);
            s_hits[y][x]++;
        }
    }
}

static void on_tx(int command, const uint8_t *data, size_t length)
{
    /* the real io waits for the queued transfer here, so its bytes must still be the ones queued */
    EXPECT(!s_queued || !memcmp(s_queued, s_queued_copy, s_queued_length), "the buffer changed while its transfer was in flight");
    s_queued = NULL;
    s_param_writes_after_colour += s_colour_calls && command == 0x2C;
    if (command == 0x2A || command == 0x2B) {
        int *bounds = command == 0x2A ? s_column : s_row;
        bounds[0] = data[0] << 8 | data[1];
        bounds[1] = data[2] << 8 | data[3];
    } else {
        EXPECT(command == 0x2C, "command %02X", command);
        land(data, length);
    }
}

static void on_color(int command, const void *color, size_t length)
{
    EXPECT(command == 0x2C && length <= sizeof s_queued_copy, "colour command %02X of %zu bytes", command, length);
    s_colour_calls++;
    s_queued = color;
    s_queued_length = length;
    memcpy(s_queued_copy, color, length);
    land(color, length);
}

static esp_err_t inner_step(esp_lcd_panel_t *panel) { (void) panel; strcat(s_inner, "s"); return ESP_OK; }
static esp_err_t inner_del(esp_lcd_panel_t *panel) { (void) panel; strcat(s_inner, "d"); return ESP_OK; }
static esp_err_t inner_flag(esp_lcd_panel_t *panel, bool on) { (void) panel; strcat(s_inner, on ? "1" : "0"); return ESP_OK; }
static esp_err_t inner_mirror(esp_lcd_panel_t *panel, bool x, bool y) { (void) panel; strcat(s_inner, x && !y ? "m" : "?"); return ESP_OK; }

static void expected(uint16_t pixel, uint8_t bytes[3])
{
    unsigned r = pixel >> 11, g = (pixel >> 5) & 63, b = pixel & 31;
    bytes[0] = (uint8_t) ((r << 1 | r >> 4) << 2);
    bytes[1] = (uint8_t) (g << 2);
    bytes[2] = (uint8_t) ((b << 1 | b >> 4) << 2);
}

static void every_value(void)
{
    static uint16_t from[65536];
    static uint8_t to[65536 * 3 + 1];
    for (int value = 0; value < 65536; value++) {
        from[value] = (uint16_t) value;
    }
    to[65536 * 3] = 0x5A;
    board_io_rgb666_convert(from, to, 65536);
    for (int value = 0; value < 65536; value++) {
        uint8_t want[3];
        expected((uint16_t) value, want);
        EXPECT(!memcmp(to + value * 3, want, 3), "0x%04X: %02X %02X %02X", value, to[value * 3], to[value * 3 + 1], to[value * 3 + 2]);
    }
    EXPECT(to[65536 * 3] == 0x5A, "wrote past the last pixel");
}

static void flush(esp_lcd_panel_t *panel, int x0, int y0, int x1, int y1)
{
    int width = x1 - x0, height = y1 - y0;
    uint16_t *pixels = malloc((size_t) width * (size_t) height * sizeof *pixels);
    for (int index = 0; index < width * height; index++) {
        pixels[index] = (uint16_t) (index * 40503u);
    }
    memset(s_hits, 0, sizeof s_hits);
    s_colour_calls = s_param_writes_after_colour = 0;
    EXPECT(panel->draw_bitmap(panel, x0, y0, x1, y1, pixels) == ESP_OK, "draw refused");
    EXPECT(s_colour_calls == 1 && !s_param_writes_after_colour, "%dx%d: %d queued transfers", width, height, s_colour_calls);
    for (int y = 0; y < SIDE; y++) {
        for (int x = 0; x < SIDE; x++) {
            int inside = x >= x0 + GAP_X && x < x1 + GAP_X && y >= y0 + GAP_Y && y < y1 + GAP_Y;
            EXPECT(s_hits[y][x] == inside, "%dx%d: pixel %d,%d written %d times", width, height, x, y, s_hits[y][x]);
            if (inside) {
                uint8_t want[3];
                expected(pixels[(y - y0 - GAP_Y) * width + (x - x0 - GAP_X)], want);
                EXPECT(!memcmp(s_frame[y][x], want, 3), "%dx%d: wrong colour at %d,%d", width, height, x, y);
            }
        }
    }
    free(pixels);
}

int main(void)
{
    every_value();
    static esp_lcd_panel_t inner = {.reset = inner_step, .init = inner_step, .del = inner_del, .mirror = inner_mirror,
                                    .invert_color = inner_flag, .swap_xy = inner_flag, .disp_on_off = inner_flag};
    esp_lcd_panel_t *panel = NULL;
    epd_stub_on_tx = on_tx;
    epd_stub_on_color = on_color;
    if (board_io_rgb666_new((esp_lcd_panel_io_handle_t) 1, &inner, &panel) != ESP_OK) {
        return 1;
    }
    unsigned before = epd_stub_now_ms;
    panel->reset(panel);
    EXPECT(epd_stub_now_ms - before >= 120, "reset returned after %u ms, Sleep Out needs 120", epd_stub_now_ms - before);
    panel->init(panel);
    panel->mirror(panel, true, false);
    panel->swap_xy(panel, true);
    panel->invert_color(panel, false);
    panel->disp_on_off(panel, true);
    panel->set_gap(panel, GAP_X, GAP_Y);
    flush(panel, 0, 0, 480, 320);    /* many slices */
    flush(panel, 7, 11, 324, 18);    /* odd width, a last slice shorter than the others */
    flush(panel, 100, 200, 101, 201);
    flush(panel, 0, 0, 480, 4);      /* exactly one slice */
    flush(panel, 0, 0, 320, 480);    /* turned */
    EXPECT(panel->draw_bitmap(panel, 0, 0, BOARD_IO_RGB666_SLICE_PIXELS + 1, 1, s_frame) == ESP_ERR_INVALID_ARG, "a row wider than a slice");
    panel->del(panel);
    EXPECT(!strcmp(s_inner, "ssm101d"), "the inner panel got %s", s_inner);
    printf("rgb666: 65536 values and 5 flushes, %d failures\n", s_failures);
    return s_failures != 0;
}
