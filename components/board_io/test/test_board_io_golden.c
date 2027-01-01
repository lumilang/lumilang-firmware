/* @req HW-97 @req HW-152. The panel's esp_lcd call stream per board: board_io's driver table, built with the panel's switches, and
 * the panel's own bring-up (board_io_screen_open) against a recording fake. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io.h"
#include "board_io_display.h"
#include "board_io_sequences.h"
#include "board_io_st7701.h"
#include "dcs_panel.h"
#include "epd_panel.h"
#include "lcd_trace.h"


/* ---- the recording fake: what esp_lcd, the SPI master and the heap would answer ---- */

struct sim_lcd_io { int unused; };   // namecheck: ok the stub header's struct tag
struct sim_lcd_i80 { int unused; };   // namecheck: ok the stub header's struct tag

static struct sim_lcd_io s_io_object;
static struct sim_lcd_i80 s_i80_object;
static struct sim_lcd_panel s_panel_object;

const char *esp_err_to_name(esp_err_t error) { return error == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }
size_t heap_caps_get_free_size(uint32_t caps) { return (caps & MALLOC_CAP_SPIRAM) ? 7u << 20 : 100u << 10; }

/* The i80 read line is driven high without a trace line; a case that reaches the st7701 init bus is a case written wrong. */
void vTaskDelay(TickType_t ticks) { (void) ticks; abort(); }   // namecheck: ok FreeRTOS's name
esp_err_t gpio_set_level(int gpio, uint32_t level) { (void) gpio; (void) level; return ESP_OK; }
esp_err_t gpio_config(const gpio_config_t *config) { (void) config; return ESP_OK; }
void esp_rom_delay_us(uint32_t microseconds) { (void) microseconds; abort(); }

static int s_spi_max_transfer;

esp_err_t spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *config, spi_dma_chan_t dma)
{
    (void) host; (void) dma;
    s_spi_max_transfer = config->max_transfer_sz;
    lcd_trace_spi_bus(config);
    return ESP_OK;
}

esp_err_t spi_bus_free(spi_host_device_t host) { (void) host; return ESP_OK; }

esp_err_t esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus, const esp_lcd_panel_io_spi_config_t *config,
                                   esp_lcd_panel_io_handle_t *out)
{
    (void) bus;
    lcd_trace_io_spi(config);
    *out = &s_io_object;
    return ESP_OK;
}

esp_err_t esp_lcd_new_i80_bus(const esp_lcd_i80_bus_config_t *config, esp_lcd_i80_bus_handle_t *out)
{
    lcd_trace_i80_bus(config);
    *out = &s_i80_object;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_i80(esp_lcd_i80_bus_handle_t bus, const esp_lcd_panel_io_i80_config_t *config,
                                   esp_lcd_panel_io_handle_t *out)
{
    (void) bus;
    lcd_trace_io_i80(config);
    *out = &s_io_object;
    return ESP_OK;
}

static esp_err_t new_panel(const char *driver, const esp_lcd_panel_dev_config_t *config, int quad, int buffer,
                           esp_lcd_panel_handle_t *out)
{
    lcd_trace_panel_new(driver, config, quad, buffer);
    s_panel_object.driver = driver;
    s_panel_object.bgr = config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR;
    *out = &s_panel_object;
    return ESP_OK;
}

#define PLAIN_DRIVER(function, name) \
    esp_err_t function(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config, \
                       esp_lcd_panel_handle_t *out) \
    { \
        (void) io; \
        return new_panel(name, config, -1, -1, out); \
    }
PLAIN_DRIVER(esp_lcd_new_panel_ili9341, "ili9341")
PLAIN_DRIVER(esp_lcd_new_panel_st7789, "st7789")
PLAIN_DRIVER(esp_lcd_new_panel_st7796, "st7796")
PLAIN_DRIVER(esp_lcd_new_panel_gc9a01, "gc9a01")
PLAIN_DRIVER(esp_lcd_new_panel_st7735, "st7735")

static const char *dcs_driver_name(const dcs_panel_config_t *config)
{
    static const struct { board_io_panel_kind_t kind; const char *name; } ROWS[] = {
        {BOARD_IO_PANEL_SSD1963, "ssd1963"}, {BOARD_IO_PANEL_SSD1351, "ssd1351"}, {BOARD_IO_PANEL_GC9107, "gc9107"}, {BOARD_IO_PANEL_HX8357D, "hx8357d"}};
    for (size_t row = 0; row < sizeof ROWS / sizeof ROWS[0]; row++) {
        if (config->init == board_io_sequence(ROWS[row].kind)->steps) {
            return ROWS[row].name;
        }
    }
    return "unknown";
}

esp_err_t dcs_panel_new(esp_lcd_panel_io_handle_t io, const dcs_panel_config_t *config, esp_lcd_panel_handle_t *out)
{
    (void) io;
    esp_lcd_panel_dev_config_t device = lcd_trace_dcs_device(config);
    /* the dcs_panel.c rows; test_board_io_dcs.c holds their bytes */
    return new_panel(dcs_driver_name(config), &device, -1, -1, out);
}

esp_err_t esp_lcd_new_panel_ili9488(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                    size_t buffer_size, esp_lcd_panel_handle_t *out)
{
    (void) io;
    return new_panel("ili9488", config, -1, buffer_size != 0, out);
}

/* Reached only through a handle's disp_on_off, which this trace records at esp_lcd_panel_disp_on_off; test_board_io_axs15231b.c holds its bytes. */
esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *parameters, size_t size)
{
    (void) io;
    lcd_trace_line("io_param %X %p %zu", (unsigned) command, parameters, size);
    return ESP_OK;
}

#define QUAD_DRIVER(function, name, vendor_type) \
    esp_err_t function(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config, \
                       esp_lcd_panel_handle_t *out) \
    { \
        (void) io; \
        const vendor_type *vendor = config->vendor_config; \
        return new_panel(name, config, vendor->flags.use_qspi_interface, -1, out); \
    }
QUAD_DRIVER(esp_lcd_new_panel_axs15231b, "axs15231b", axs15231b_vendor_config_t)
QUAD_DRIVER(esp_lcd_new_panel_sh8601, "sh8601", sh8601_vendor_config_t)
QUAD_DRIVER(esp_lcd_new_panel_co5300, "co5300", co5300_vendor_config_t)

/* epd_panel.c needs timers and GPIOs; its bytes are epd.trace's (test_board_io_epd.c), so here only the construction is recorded. */
esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *config, esp_lcd_panel_handle_t *out)
{
    (void) io;
    lcd_trace_line("panel_new driver=%s reset=%d busy=%d size=%dx%d colour=%d",
                   config->controller == EPD_UC8179 ? "uc8179" : "ssd1683", config->rst, config->busy, config->width,
                   config->height, config->colour);
    s_panel_object.driver = NULL;   /* no stand-in init rows: the command stream is not this trace's */
    *out = &s_panel_object;
    return ESP_OK;
}

esp_err_t esp_lcd_new_rgb_panel(const esp_lcd_rgb_panel_config_t *config, esp_lcd_panel_handle_t *out)
{
    lcd_trace_rgb(config);
    s_panel_object.driver = NULL;   /* an RGB panel scans; no command table follows */
    *out = &s_panel_object;
    return ESP_OK;
}

esp_err_t esp_lcd_rgb_panel_restart(esp_lcd_panel_handle_t panel) { (void) panel; return ESP_OK; }

esp_err_t esp_lcd_rgb_panel_register_event_callbacks(esp_lcd_panel_handle_t panel,
                                                     const esp_lcd_rgb_panel_event_callbacks_t *callbacks, void *context)
{
    (void) panel; (void) context;
    lcd_trace_line("rgb_vsync_callback %d", callbacks->on_vsync != NULL);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel)
{
    (void) panel;
    lcd_trace_line("panel_reset");
    return ESP_OK;
}

esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel)
{
    (void) panel;
    lcd_trace_line("panel_del");
    return ESP_OK;
}

esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel)
{
    lcd_trace_line("panel_init");
    if (panel->driver) {
        lcd_trace_panel_init(panel->driver, panel->bgr);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_panel_set_gap(esp_lcd_panel_handle_t panel, int x, int y)
{
    (void) panel;
    lcd_trace_line("panel_gap %d %d", x, y);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_invert_color(esp_lcd_panel_handle_t panel, bool on)
{
    (void) panel;
    lcd_trace_line("panel_invert %d", on);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_swap_xy(esp_lcd_panel_handle_t panel, bool swap_axes)
{
    (void) panel;
    lcd_trace_line("panel_swap_xy %d", swap_axes);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_mirror(esp_lcd_panel_handle_t panel, bool mirror_x, bool mirror_y)
{
    (void) panel;
    lcd_trace_line("panel_mirror %d %d", mirror_x, mirror_y);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on)
{
    (void) panel;
    lcd_trace_line("panel_disp_on %d", on);
    return ESP_OK;
}

/* ---- the cases ---- */

typedef struct {
    char id[40], controller[40], bus[8], flags[200];
    int width, height, pins[8], data[16], data_width, gap_x, gap_y;
} golden_case_t;

static int integers(const char *text, int *out, int count)
{
    int found = 0;
    for (const char *cursor = text; found < count && *cursor;) {
        char *end;
        out[found++] = (int) strtol(cursor, &end, 10);
        if (end == cursor) {
            return -1;
        }
        cursor = *end == ',' ? end + 1 : end;
    }
    return found;
}

static bool has_flag(const golden_case_t *golden, const char *flag)
{
    size_t length = strlen(flag);
    for (const char *at = golden->flags; (at = strstr(at, flag)); at++) {
        bool starts = at == golden->flags || at[-1] == ',';
        if (starts && (at[length] == ',' || at[length] == '\0' || at[length] == '=')) {
            return true;
        }
    }
    return false;
}

static const char *flag_value(const golden_case_t *golden, const char *flag)
{
    const char *at = strstr(golden->flags, flag);
    return at ? at + strlen(flag) : NULL;
}

static void run_rgb(const golden_case_t *golden)
{
    board_io_rgb_t rgb = {
        .controller = golden->controller,
        .width = golden->width, .height = golden->height,
        .pclk_hz = atoi(flag_value(golden, "pclk=")),
        .hsync_idle_low = has_flag(golden, "hsync_low"), .vsync_idle_low = has_flag(golden, "vsync_low"),
        .pclk_neg = has_flag(golden, "pclk_neg"),
        .de = golden->pins[0], .vsync = golden->pins[1], .hsync = golden->pins[2], .pclk = golden->pins[3],
        .data = golden->data,
        .board = golden->id,
        .bounce_lines = atoi(flag_value(golden, "bounce=")),
        .restart_vsync = has_flag(golden, "restart"),
    };
    sscanf(flag_value(golden, "hsync="), "%d:%d:%d", &rgb.sync.hsync_pulse, &rgb.sync.hsync_back, &rgb.sync.hsync_front);
    sscanf(flag_value(golden, "vsync="), "%d:%d:%d", &rgb.sync.vsync_pulse, &rgb.sync.vsync_back, &rgb.sync.vsync_front);
    esp_lcd_panel_handle_t panel = NULL;
    board_io_rgb_open(&rgb, &panel);
}

/* The panel's own bring-up (board_io_screen_open), with the figures panel_display.c's draw buffer would give left at 1. */
static void run_case(const golden_case_t *golden)
{
    if (!strcmp(golden->bus, "rgb")) {
        run_rgb(golden);
        return;
    }
    const bool qspi = !strcmp(golden->bus, "qspi");
    board_io_screen_config_t config = {
        .controller = golden->controller,
        .bus = qspi ? BOARD_IO_SCREEN_QSPI : !strcmp(golden->bus, "i80") ? BOARD_IO_SCREEN_I80 : BOARD_IO_SCREEN_SPI,
        .width = golden->width, .height = golden->height,
        .data = golden->data, .data_width = golden->data_width,
        .miso_fallback = -1,
        .busy_gpio = golden->pins[7],
        .buffer_pixels = 1,   /* the panel passes its draw-buffer pixels; the host cannot size them */
        .bgr = has_flag(golden, "bgr"), .colour = false,
        .gap_x = golden->gap_x, .gap_y = golden->gap_y, .invert = has_flag(golden, "invert"),
    };
    memcpy(config.signals, golden->pins, sizeof config.signals);
    board_io_panel_kind_t kind;
    if (board_io_lcd_choose(golden->controller, &kind) == BOARD_IO_LCD_FALLTHROUGH && !qspi) {
        lcd_trace_line("fallthrough: driven with the ILI9341 init");
    }
    board_io_screen_t screen;
    if (board_io_screen_open(&config, &screen) == ESP_ERR_NOT_SUPPORTED) {
        lcd_trace_line("refused: no driver here for controller %s", golden->controller);
    }
}

/* Every step set to a value no board uses, so a slip in any argument or in the order shows (the boards leave mirror and swap alone). */
static void screen_start_case(void)
{
    struct sim_lcd_panel bare = {0};   /* no driver: panel_init has no stand-in rows to trace */
    esp_lcd_panel_handle_t panel = &bare;
    board_io_screen_start_t start = {.set_swap_axes = true, .swap_axes = true, .gap_x = 3, .gap_y = 4, .set_invert = true, .invert = true,
                                     .set_mirror = true, .mirror_x = true, .mirror_y = false};
    lcd_trace_reset();
    board_io_screen_start(panel, &start);
    printf("== screen_start\n%s", lcd_trace_text());
}

/* The figures the cases leave at zero or unset: transfer size, the MISO fallback, a refused controller, and the ST7735's restated state. */
static void open_limits_case(void)
{
    static const struct { const char *name, *controller; } rows[] = {
        {"spi", "ST7789"}, {"epd", "SSD1683"}, {"st7735", "ST7735"}, {"unknown", "NOSUCH1"},
    };
    printf("== open_limits\n");
    for (size_t index = 0; index < sizeof rows / sizeof rows[0]; index++) {
        board_io_screen_config_t config = {.controller = rows[index].controller, .bus = BOARD_IO_SCREEN_SPI, .width = 80, .height = 160,
                                           .signals = {5, 3, -1, 4, 2, 1, -1, -1}, .miso_fallback = 9, .busy_gpio = 6,
                                           .buffer_pixels = 1, .max_transfer = 7};
        board_io_screen_t screen;
        lcd_trace_reset();
        s_spi_max_transfer = -1;
        esp_err_t result = board_io_screen_open(&config, &screen);
        printf("-- %s result=%d max_transfer=%d\n%s", rows[index].name, (int) result, s_spi_max_transfer, lcd_trace_text());
    }
}

/* ---- an ST7701's 3-wire init as it reaches the bus: one line per command with its parameters ---- */

static int s_init_level[3] = {1, 0, 0}, s_init_bits, s_init_word;
static char s_init_line[96];

static void init_pin(void *context, int which, int level)
{
    (void) context;
    if (which == 0 && level && !s_init_level[0] && s_init_line[0]) {   /* CS released: the command is whole */
        lcd_trace_line("%s", s_init_line);
        s_init_line[0] = '\0';
    }
    if (which == 1 && level && !s_init_level[1] && !s_init_level[0]) {   /* SCK rising while CS is low */
        s_init_word = (s_init_word << 1) | s_init_level[2];
        if (++s_init_bits == 9) {
            size_t used = strlen(s_init_line);
            snprintf(s_init_line + used, sizeof s_init_line - used, used ? " %02X" : "st7701 %02X", s_init_word & 0xFF);
            s_init_bits = s_init_word = 0;
        }
    }
    s_init_level[which] = level;
}

static void init_wait(void *context, int milliseconds)
{
    (void) context;
    lcd_trace_line("st7701_wait %d", milliseconds);
}

/* @req HW-31 @req HW-89. The listed ST7701 boards' init through board_io_rgb_open as their files set it, then the Guition one with BGR. */
static void st7701_order_case(void)
{
    static const int DATA[16] = {0};
    static const struct { const char *board; bool bgr; } ROWS[] = {
        {"esp32-4848s040c", false}, {"waveshare-esp32-s3-smart-86-box", false}, {"esp32-4848s040c", true},
    };
    const st7701_port_t port = {.pin = init_pin, .wait_ms = init_wait};
    printf("== st7701_order\n");
    for (size_t row = 0; row < sizeof ROWS / sizeof ROWS[0]; row++) {
        board_io_rgb_t rgb = {.controller = "ST7701", .width = 480, .height = 480, .pclk_hz = 12500000, .data = DATA,
                              .board = ROWS[row].board, .init_port = &port, .bgr = ROWS[row].bgr};
        esp_lcd_panel_handle_t panel = NULL;
        lcd_trace_reset();
        board_io_rgb_open(&rgb, &panel);
        printf("-- %s bgr=%d\n%s", ROWS[row].board, ROWS[row].bgr, lcd_trace_text());
    }
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*run)(void); } ONE_OFF[] = {
        {"open_limits", open_limits_case}, {"screen_start", screen_start_case}, {"st7701_order", st7701_order_case}};
    for (size_t trace = 0; argc == 2 && trace < sizeof ONE_OFF / sizeof ONE_OFF[0]; trace++) {
        if (!strcmp(argv[1], ONE_OFF[trace].name)) {
            ONE_OFF[trace].run();
            return 0;
        }
    }
    if (argc != 2) {
        fprintf(stderr, "usage: test_board_io_golden cases.tsv\n");
        return 2;
    }
    FILE *file = fopen(argv[1], "r");
    char line[600];
    if (!file) {
        perror(argv[1]);
        return 2;
    }
    while (fgets(line, sizeof line, file)) {
        if (line[0] == '#' || line[0] == '\n') {
            continue;
        }
        char *column[9] = {0};
        char *cursor = line;
        for (int index = 0; index < 9 && cursor; index++) {
            column[index] = strsep(&cursor, "\t\n");
        }
        golden_case_t golden = {.width = atoi(column[3]), .height = atoi(column[4])};
        snprintf(golden.id, sizeof golden.id, "%s", column[0]);
        snprintf(golden.controller, sizeof golden.controller, "%s", column[1]);
        snprintf(golden.bus, sizeof golden.bus, "%s", column[2]);
        snprintf(golden.flags, sizeof golden.flags, "%s", column[7]);
        integers(column[5], golden.pins, 8);
        if (strcmp(column[6], "-")) {
            golden.data_width = integers(column[6], golden.data, 16);
        }
        const char *gap = flag_value(&golden, "gap=");
        if (gap) {
            sscanf(gap, "%d:%d", &golden.gap_x, &golden.gap_y);
        }
        lcd_trace_reset();
        run_case(&golden);
        printf("== %s %s\n%s", golden.id, golden.bus, lcd_trace_text());
    }
    fclose(file);
    return 0;
}
