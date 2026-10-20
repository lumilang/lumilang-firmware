/* @req HW-97. The panel's esp_lcd call stream per board: board_io's driver table, built with the panel's switches, and
 * panel_display.c's bring-up order (open_bus, start_panel_driver, start_lcd) against a recording fake. The order is
 * restated here and held to the source by tools/lcdgolden.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io.h"
#include "board_io_display.h"
#include "board_io_sequences.h"
#include "dcs_panel.h"
#include "epd_panel.h"
#include "lcd_trace.h"

#define I80_PCLK_HZ (20 * 1000 * 1000)

/* ---- the recording fake: what esp_lcd, the SPI master and the heap would answer ---- */

struct sim_lcd_io { int unused; };   // namecheck: ok the stub header's struct tag
struct sim_lcd_i80 { int unused; };   // namecheck: ok the stub header's struct tag
struct sim_lcd_panel { const char *driver; bool bgr; };   // namecheck: ok the stub header's struct tag

static struct sim_lcd_io s_io_object;
static struct sim_lcd_i80 s_i80_object;
static struct sim_lcd_panel s_panel_object;

const char *esp_err_to_name(esp_err_t error) { return error == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }
size_t heap_caps_get_free_size(uint32_t caps) { return (caps & MALLOC_CAP_SPIRAM) ? 7u << 20 : 100u << 10; }

/* board_io_st7701.c links for its own test; a case that reaches the init bus is a case written wrong. */
void vTaskDelay(TickType_t ticks) { (void) ticks; abort(); }   // namecheck: ok FreeRTOS's name
esp_err_t gpio_set_level(int gpio, uint32_t level) { (void) gpio; (void) level; abort(); }
esp_err_t gpio_config(const gpio_config_t *config) { (void) config; abort(); }
void esp_rom_delay_us(uint32_t microseconds) { (void) microseconds; abort(); }

esp_err_t spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *config, spi_dma_chan_t dma)
{
    (void) host; (void) dma;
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
        if (config->init == board_io_sequence(ROWS[row].kind)->commands) {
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

static bool is_epd(const golden_case_t *golden)
{
    return !strcmp(golden->bus, "spi") && (strstr(golden->controller, "SSD1683") || strstr(golden->controller, "UC8179"));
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

/* panel_display.c open_bus() */
static esp_lcd_panel_io_handle_t open_bus(const golden_case_t *golden, board_io_panel_kind_t kind)
{
    esp_lcd_panel_io_handle_t io = NULL;
    const int *pins = golden->pins;
    if (!strcmp(golden->bus, "i80")) {
        board_io_i80_bus_t bus = {.wr = pins[0], .dc = pins[2], .data = golden->data, .data_width = golden->data_width};
        esp_lcd_i80_bus_handle_t handle = NULL;
        board_io_i80_bus_open(&bus, &handle);
        board_io_i80_io_t io_config = {.cs = pins[3], .pclk_hz = I80_PCLK_HZ, .queue_depth = 10};
        board_io_i80_io_open(handle, &io_config, &io);
    } else if (!strcmp(golden->bus, "qspi")) {
        board_io_qspi_bus_t bus = {.sclk = pins[0], .data = {pins[1], pins[2], pins[3], pins[4]}};
        board_io_qspi_bus_open(&bus);
        board_io_qspi_io_t io_config = {.cs = pins[5], .pclk_hz = 40 * 1000 * 1000, .spi_mode = board_io_qspi_mode(kind),
                                        .queue_depth = 10};
        board_io_qspi_io_open(&io_config, &io);
    } else {
        board_io_spi_bus_t bus = {.sclk = pins[0], .mosi = pins[1], .miso = pins[2]};
        board_io_spi_bus_open(&bus);
        board_io_spi_io_t io_config = {.cs = pins[3], .dc = pins[4], .pclk_hz = (is_epd(golden) ? 10 : 40) * 1000 * 1000,
                                       .queue_depth = 10};
        board_io_spi_io_open(&io_config, &io);
    }
    return io;
}

/* False when panel_display.c would not bring this case up. */
static bool choose_driver(const golden_case_t *golden, board_io_panel_kind_t *kind)
{
    board_io_lcd_choice_t choice = board_io_lcd_choose(golden->controller, kind);
    if (choice == BOARD_IO_LCD_REFUSED || (!strcmp(golden->bus, "qspi") && choice != BOARD_IO_LCD_OWN)) {
        lcd_trace_line("refused: no driver here for controller %s", golden->controller);
        return false;
    }
    if (choice == BOARD_IO_LCD_FALLTHROUGH) {
        lcd_trace_line("fallthrough: driven with the ILI9341 init");
    }
    return true;
}

static void run_case(const golden_case_t *golden)
{
    board_io_panel_kind_t kind;
    if (!strcmp(golden->bus, "rgb")) {
        run_rgb(golden);
        return;
    }
    if (!choose_driver(golden, &kind)) {
        return;
    }
    esp_lcd_panel_io_handle_t io = open_bus(golden, kind);
    bool qspi = !strcmp(golden->bus, "qspi");
    board_io_panel_args_t args = {
        .io = io,
        .reset_gpio = golden->pins[!strcmp(golden->bus, "spi") ? 5 : qspi ? 6 : 4],
        .quad = qspi,
        .bgr = has_flag(golden, "bgr"),
        .buffer_pixels = 1,   /* the panel passes its draw-buffer pixels; the host cannot size them */
        .busy_gpio = is_epd(golden) ? golden->pins[7] : -1,
        .width = golden->width,
        .height = golden->height,
    };
    esp_lcd_panel_handle_t panel = NULL;
    board_io_panel_driver(kind)->create(&args, &panel);
    bool restate = kind == BOARD_IO_PANEL_ST7735;   /* panel_display.c screen_start() */
    board_io_screen_start_t start = {.gap_x = golden->gap_x, .gap_y = golden->gap_y, .set_invert = has_flag(golden, "invert") || restate,
                                     .invert = has_flag(golden, "invert"), .set_mirror = restate};
    board_io_screen_start(panel, &start);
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

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "screen_start")) {
        screen_start_case();
        return 0;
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
