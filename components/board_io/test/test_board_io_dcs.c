/* @req HW-165. dcs_panel.c on a fake io, clock and GPIO: the bytes a table goes out as, the pauses between them, and what mirror, swap, invert,
 * the window and bgr add. "sequence" lines are the table board_io_sequence() holds (golden/<name>.sequence is the same bytes read out of the pinned
 * source); "wire" lines are what reached the io. With a file of golden/drivers.tsv's
 * rows it prints each row's hash instead. Nothing here ran on a display. */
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

static int print_sequence(const dcs_table_t *sequence, const char *source, char lines[][160])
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

static const dcs_table_t *open_table(board_io_panel_kind_t kind, dcs_panel_config_t *config, esp_lcd_panel_handle_t *panel)
{
    const dcs_table_t *sequence = board_io_sequence(kind);
    *config = (dcs_panel_config_t) {.table = *sequence, .name = board_io_panel_name(kind), .reset_gpio = RESET_PIN, .bgr = false};
    return dcs_panel_new((esp_lcd_panel_io_handle_t) 1, config, panel) == ESP_OK ? sequence : NULL;
}

static int check_table(board_io_panel_kind_t kind, const char *name, const char *source)
{
    char table[64][160];
    esp_lcd_panel_handle_t panel;
    dcs_panel_config_t config;
    const dcs_table_t *sequence = open_table(kind, &config, &panel);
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

/* ---- one hash per line of settings: every byte, command and reset level a start, three draws and a display off make (golden/drivers.tsv) ---- */

static uint32_t s_hash;

static void hash_bytes(const void *bytes, size_t length)
{
    for (size_t index = 0; index < length; index++) {
        s_hash = (s_hash ^ ((const uint8_t *) bytes)[index]) * 16777619u;   /* FNV-1a */
    }
}

static void hash_event(char kind, int value, const void *data, size_t length)
{
    const uint32_t head[3] = {(uint32_t) kind, (uint32_t) value, (uint32_t) length};
    hash_bytes(head, sizeof head);
    hash_bytes(data, data ? length : 0);
}

static void hash_tx(int command, const uint8_t *data, size_t length) { hash_event('t', command, data, length); }
static void hash_color(int command, const void *color, size_t length) { (void) color; hash_event('p', command, NULL, length); }
static void hash_gpio(int pin, int level) { (void) pin; hash_event('g', level, NULL, 0); }

static int hash_rows(const char *path)
{
    static const uint16_t pixels[1];
    FILE *file = fopen(path, "r");
    char line[200], name[16];
    int reset, bgr, invert, mirror_x, mirror_y, swap, gap_x, gap_y, width, height, quad;
    epd_stub_on_tx = hash_tx, epd_stub_on_color = hash_color, epd_stub_on_gpio = hash_gpio;
    while (file && fgets(line, sizeof line, file)) {
        if (sscanf(line, "%15s %d %d %d %d %d %d %d %d %d %d %d", name, &reset, &bgr, &invert, &mirror_x, &mirror_y, &swap, &gap_x, &gap_y, &width, &height,
                   &quad) != 12) {
            continue;
        }
        int kind = BOARD_IO_PANEL_UNKNOWN + 1;
        while (strcmp(board_io_panel_name(kind), name)) {
            kind++;
        }
        const dcs_panel_config_t config = {.table = *board_io_sequence(kind), .name = name, .reset_gpio = reset ? RESET_PIN : -1, .bgr = bgr, .quad = quad};
        esp_lcd_panel_handle_t panel;
        s_hash = 2166136261u;
        if (dcs_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) != ESP_OK) {
            return 1;
        }
        panel->reset(panel), panel->init(panel), panel->set_gap(panel, gap_x, gap_y), panel->invert_color(panel, invert);
        if (mirror_x || mirror_y) {
            panel->mirror(panel, mirror_x, mirror_y);
        }
        if (swap) {
            panel->swap_xy(panel, true);
        }
        panel->disp_on_off(panel, true);
        panel->draw_bitmap(panel, 0, 0, width, 10, pixels);
        panel->draw_bitmap(panel, 0, 10, width, 20, pixels);
        panel->draw_bitmap(panel, width - 8, height - 8, width, height, pixels);
        panel->disp_on_off(panel, false);
        panel->del(panel);
        printf("%.*s\t%08x\n", (int) strcspn(line, "\n"), line, s_hash);
    }
    return !file || fclose(file);
}

static const struct { board_io_panel_kind_t kind; const char *name, *source; } TABLES[] = {
    {BOARD_IO_PANEL_SSD1963, "ssd1963", "Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1963_Init.h:308-395 SSD1963_800BD_DRIVER, PLL wait 100 ms per datasheet"},
    {BOARD_IO_PANEL_SSD1351, "ssd1351", "Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1351_Init.h:2-34 and SSD1351_Rotation.h:6-32 rotation 0"},
    {BOARD_IO_PANEL_GC9107, "gc9107", "espressif/esp-iot-solution@4962410c80 esp_lcd_gc9107.c:94,179-206,211-213 with FE EF per datasheet V1.2"},
    {BOARD_IO_PANEL_HX8357D, "hx8357d", "adafruit/Adafruit_HX8357_Library@01709163bc Adafruit_HX8357.cpp:254-354 initd"},
    {BOARD_IO_PANEL_ILI9341, "ili9341", "espressif/esp_lcd_ili9341 2.1.0"},
    {BOARD_IO_PANEL_ILI9488, "ili9488", "atanisoft/esp_lcd_ili9488 1.1.1"},
    {BOARD_IO_PANEL_GC9A01, "gc9a01", "espressif/esp_lcd_gc9a01 2.0.4"},
    {BOARD_IO_PANEL_ST7735, "st7735", "waveshare/esp_lcd_st7735 2.0.0"},
    {BOARD_IO_PANEL_ST7789, "st7789", "ESP-IDF v6.1.1 esp_lcd_panel_st7789.c"},
    {BOARD_IO_PANEL_ST7796, "st7796", "espressif/esp_lcd_st7796 1.5.0"},
    {BOARD_IO_PANEL_AXS15231B, "axs15231b", "espressif/esp_lcd_axs15231b 2.1.1~1"},
    {BOARD_IO_PANEL_SH8601, "sh8601", "espressif/esp_lcd_sh8601 2.0.1~1"},
    {BOARD_IO_PANEL_CO5300, "co5300", "espressif/esp_lcd_co5300 2.2.0"},
};

int main(int argc, char **argv)
{
    if (argc == 2) {
        return hash_rows(argv[1]);
    }
    epd_stub_on_tx = on_tx;
    epd_stub_on_color = on_color;
    epd_stub_on_gpio = on_gpio;
    for (size_t row = 0; row < sizeof TABLES / sizeof TABLES[0]; row++) {
        if (check_table(TABLES[row].kind, TABLES[row].name, TABLES[row].source)) {
            return 1;
        }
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
    config.table.steps = NULL;
    printf("no table %d\n", dcs_panel_new((esp_lcd_panel_io_handle_t) 1, &config, &panel) == ESP_ERR_INVALID_ARG);
    return 0;
}
