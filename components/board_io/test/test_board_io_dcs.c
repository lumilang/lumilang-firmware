/* @req HW-165. dcs_panel.c on a fake io, clock and GPIO: the bytes a table goes out as, the pauses between them, and what mirror, swap, invert,
 * the window and bgr add. "sequence" lines are the table board_io_sequence() holds (golden/<name>.sequence is the same bytes read out of the pinned
 * source); "wire" lines are what reached the io. Nothing here ran on a display. */
#include <stdio.h>
#include <string.h>

#include "board_io_sequences.h"
#include "board_io_steps.h"
#include "dcs_panel.h"
#include "epd_stub.h"
#include "esp_lcd_panel_interface.h"

#define RESET_PIN 4

static unsigned s_last_ms;
static char s_wire[256][160];
static int s_wire_count;

static void say_wait(void)
{
    if (epd_stub_now_ms != s_last_ms) {
        printf("wait %u\n", epd_stub_now_ms - s_last_ms);
        s_last_ms = epd_stub_now_ms;
    }
}

static void on_tx(int command, const uint8_t *data, size_t length)
{
    say_wait();
    char line[160];
    int used = snprintf(line, sizeof line, "tx %02X", command);
    for (size_t index = 0; data && index < length; index++) {
        used += snprintf(line + used, sizeof line - (size_t) used, " %02X", data[index]);
    }
    printf("%s\n", line);
    if (s_wire_count < 256) {
        strcpy(s_wire[s_wire_count++], line);
    }
}

static void on_color(int command, const void *color, size_t length)
{
    (void) color;
    say_wait();
    printf("color %02X bytes=%zu\n", command, length);
}

static void on_gpio(int pin, int level)
{
    say_wait();
    printf("gpio %d=%d\n", pin, level);
}

static int print_sequence(const board_io_sequence_t *sequence, const char *source, char lines[][160])
{
    printf("sequence %s\n", source);
    int count = 0;
    for (const uint8_t *at = sequence->steps; at < sequence->steps + sequence->size; count++) {
        board_io_step_t each;
        at = board_io_step_read(at, &each);
        int used = snprintf(lines[count], 160, "tx %02X", each.command);
        for (size_t index = 0; index < each.length; index++) {
            used += snprintf(lines[count] + used, (size_t) (160 - used), " %02X", each.data[index]);
        }
        printf("%s%s", lines[count], each.pause_ms ? "" : "\n");
        if (each.pause_ms) {
            printf(" then %u\n", each.pause_ms);
        }
    }
    return count;
}

static const board_io_sequence_t *open_table(board_io_panel_kind_t kind, dcs_panel_config_t *config, esp_lcd_panel_handle_t *panel)
{
    const board_io_sequence_t *sequence = board_io_sequence(kind);
    *config = (dcs_panel_config_t) {.dialect = kind == BOARD_IO_PANEL_SSD1351 ? DCS_DIALECT_SSD1351 : DCS_DIALECT_MIPI, .reset_gpio = RESET_PIN, .bgr = false, .init = sequence->steps, .init_size = sequence->size};
    return dcs_panel_new((esp_lcd_panel_io_handle_t) 1, config, panel) == ESP_OK ? sequence : NULL;
}

static int check_table(board_io_panel_kind_t kind, const char *name, const char *source)
{
    char table[64][160];
    esp_lcd_panel_handle_t panel;
    dcs_panel_config_t config;
    const board_io_sequence_t *sequence = open_table(kind, &config, &panel);
    if (!sequence) {
        return 1;
    }
    printf("== %s\n", name);
    int count = print_sequence(sequence, source, table);
    panel->reset(panel);
    s_wire_count = 0;
    panel->init(panel);
    int matches = s_wire_count == count;
    for (int step = 0; matches && step < count; step++) {
        matches = !strcmp(s_wire[step], table[step]);
    }
    printf("init_matches_table %d\n", matches);
    panel->del(panel);
    return 0;
}

int main(void)
{
    epd_stub_on_tx = on_tx;
    epd_stub_on_color = on_color;
    epd_stub_on_gpio = on_gpio;
    if (check_table(BOARD_IO_PANEL_SSD1963, "ssd1963", "Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1963_Init.h:308-395 SSD1963_800BD_DRIVER, PLL wait 100 ms per datasheet")
        || check_table(BOARD_IO_PANEL_SSD1351, "ssd1351", "Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1351_Init.h:2-34 and SSD1351_Rotation.h:6-32 rotation 0")
        || check_table(BOARD_IO_PANEL_GC9107, "gc9107", "espressif/esp-iot-solution@4962410c80 esp_lcd_gc9107.c:94,179-206,211-213 with FE EF per datasheet V1.2")
        || check_table(BOARD_IO_PANEL_HX8357D, "hx8357d", "adafruit/Adafruit_HX8357_Library@01709163bc Adafruit_HX8357.cpp:254-354 initd")) {
        return 1;
    }
    esp_lcd_panel_handle_t panel;
    dcs_panel_config_t config;
    if (!open_table(BOARD_IO_PANEL_HX8357D, &config, &panel)) {
        return 1;
    }
    panel->reset(panel);
    panel->init(panel);

    puts("-- mirror x, then swap, invert, a window, display on");
    panel->mirror(panel, true, false);
    panel->swap_xy(panel, true);
    panel->invert_color(panel, true);
    panel->set_gap(panel, 0, 0);
    uint16_t pixels[80] = {0};
    panel->draw_bitmap(panel, 10, 20, 18, 30, pixels);
    panel->disp_on_off(panel, true);
    panel->del(panel);

    puts("-- bgr and no reset pin");
    config.reset_gpio = -1;
    config.bgr = true;
    dcs_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel);
    panel->reset(panel);
    panel->init(panel);
    panel->del(panel);

    puts("-- ssd1351 dialect: mirror x, swap, invert, a window, display on");
    if (!open_table(BOARD_IO_PANEL_SSD1351, &config, &panel)) {
        return 1;
    }
    panel->reset(panel);
    panel->init(panel);
    panel->mirror(panel, true, false);
    panel->swap_xy(panel, true);
    panel->invert_color(panel, true);
    panel->draw_bitmap(panel, 10, 20, 18, 30, pixels);
    panel->disp_on_off(panel, true);
    panel->del(panel);

    puts("-- refused");
    config.init = NULL;
    printf("no table %d\n", dcs_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_ERR_INVALID_ARG);
    return 0;
}
