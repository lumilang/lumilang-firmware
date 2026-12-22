/* @req HW-248. A raw parallel e-paper as an esp_lcd panel: a full refresh of darken, lighten and neutral frames around the grey
 * passes of the board's matrix (epd_waveform.h), one row of 2-bit codes per i80 transfer from two DMA rows, the gate walked in
 * software. Timing follows FastEPD (Apache-2.0, NOTICE); changed: board_io's i80 bus, board data, supply and line hooks, and each
 * frame's last row waited out. The supplies are off between refreshes. */
#include "sdkconfig.h"
#include "epd_parallel.h"

#include <stdlib.h>
#include <string.h>

#include "board_io_display.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_interface.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"

#include "epd_waveform.h"

static const char *TAG = "epd_parallel";

#if SOC_LCD_I80_SUPPORTED

#define ROW_MARGIN_US 50       /* the transfer-done interrupt's latency on top of the row's own time on the wire */
#define FRAME_GAP_US 230
#define ENABLE_GAP_US 100
#define DISABLE_GAP_US 1000
#define DEFAULT_CLEAR_FRAMES 8
#define DEFAULT_PASSES 8

typedef struct {
    esp_lcd_panel_t base;
    epd_parallel_config_t config;
    esp_lcd_i80_bus_handle_t bus;
    esp_lcd_panel_io_handle_t io;
    uint8_t *rows[2];          /* internal DMA: one row's codes, then its padding */
    size_t send_bytes;
    int row_wait_us;           /* twice a row's time on the wire, plus the margin: longer means the transfer was lost */
    int command;               /* -1: no command phase; 0: the empty command word of the clock fix */
    volatile bool sending;
    bool failed;
    epd_waveform_pass_t table;
} epd_parallel_t;

static bool row_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void) io;
    (void) event;
    epd_parallel_t *panel = context;
    if (panel->config.slow_start_horizontal) {
        gpio_set_level(panel->config.start_horizontal, 1);
    }
    panel->sending = false;
    return false;
}

static void set_line(epd_parallel_t *panel, epd_parallel_line_t line, int gpio, int level)
{
    if (gpio >= 0) {
        gpio_set_level(gpio, level);
    } else if (panel->config.line(panel->config.context, line, level) != ESP_OK) {
        panel->failed = true;
    }
}

/* SPV low across one CKV pulse loads the gate shift register's first row, then CKV steps it in. */
static void gate_start(epd_parallel_t *panel)
{
    const epd_parallel_config_t *config = &panel->config;
    int clock = config->gate_clock;
    gpio_set_level(clock, 1);
    esp_rom_delay_us(7);
    set_line(panel, EPD_PARALLEL_LINE_START_VERTICAL, config->start_vertical, 0);
    esp_rom_delay_us(10);
    gpio_set_level(clock, 0);
    gpio_set_level(clock, 1);
    esp_rom_delay_us(8);
    set_line(panel, EPD_PARALLEL_LINE_START_VERTICAL, config->start_vertical, 1);
    esp_rom_delay_us(10);
    for (int pulse = 0; pulse < 3; pulse++) {
        gpio_set_level(clock, 0);
        gpio_set_level(clock, 1);
        esp_rom_delay_us(pulse < 2 ? 18 : 0);
    }
}

static bool wait_sent(epd_parallel_t *panel)
{
    for (int waited = 0; panel->sending && waited < panel->row_wait_us; waited++) {
        esp_rom_delay_us(1);
    }
    if (panel->sending) {
        panel->failed = true;   /* the LCD peripheral lost a transfer: stop rather than drive the glass blind */
    }
    return !panel->failed;
}

/* The previous row latched into the source outputs (LE) as the gate steps on, then this row on the wire. */
static void write_row(epd_parallel_t *panel, const uint8_t *row, bool step)
{
    const epd_parallel_config_t *config = &panel->config;
    if (!wait_sent(panel)) {
        return;
    }
    if (step) {
        gpio_set_level(config->gate_clock, 0);
        set_line(panel, EPD_PARALLEL_LINE_LATCH, config->latch, 1);
        set_line(panel, EPD_PARALLEL_LINE_LATCH, config->latch, 0);
    }
    if (config->slow_start_horizontal) {
        gpio_set_level(config->start_horizontal, 0);
    }
    gpio_set_level(config->gate_clock, 1);
    panel->sending = true;
    if (esp_lcd_panel_io_tx_color(panel->io, panel->command, row, panel->send_bytes) != ESP_OK) {
        panel->sending = false;
        panel->failed = true;
    }
}

static void end_frame(epd_parallel_t *panel)
{
    wait_sent(panel);
    esp_rom_delay_us(FRAME_GAP_US);
    esp_task_wdt_reset();   /* a refresh runs for seconds on the display task: a frame's end is its progress (DEV-27) */
}

/* Every pixel driven the same way: the darken, lighten and neutral frames. */
static void constant_frames(epd_parallel_t *panel, uint8_t codes, int frames)
{
    memset(panel->rows[0], codes, panel->config.width / 4);
    for (int frame = 0; frame < frames && !panel->failed; frame++) {
        gate_start(panel);
        for (int row = 0; row < panel->config.height && !panel->failed; row++) {
            write_row(panel, panel->rows[0], row > 0);
        }
        end_frame(panel);
    }
}

static void grey_frames(epd_parallel_t *panel, const uint8_t *greys)
{
    const epd_parallel_config_t *config = &panel->config;
    for (int pass = 0; pass < config->passes && !panel->failed; pass++) {
        epd_waveform_pass(config->matrix, config->passes, pass, config->mirror_x, &panel->table);
        gate_start(panel);
        for (int row = 0; row < config->height && !panel->failed; row++) {
            int source = config->mirror_y ? config->height - 1 - row : row;
            uint8_t *out = panel->rows[row & 1];   /* the other one may still be on the wire */
            epd_waveform_row(&panel->table, greys + (size_t) source * (config->width / 2), config->width, config->mirror_x, out);
            write_row(panel, out, row > 0);
        }
        end_frame(panel);
    }
}

static void supplies_off(epd_parallel_t *panel)
{
    const epd_parallel_config_t *config = &panel->config;
    if (config->power) {
        config->power(config->context, false);
    }
    for (int enable = config->enables - 1; enable >= 0; enable--) {
        gpio_set_level(config->enable[enable], 0);
        esp_rom_delay_us(DISABLE_GAP_US);
    }
    set_line(panel, EPD_PARALLEL_LINE_START_VERTICAL, config->start_vertical, 0);
}

static esp_err_t supplies_on(epd_parallel_t *panel)
{
    const epd_parallel_config_t *config = &panel->config;
    for (int enable = 0; enable < config->enables; enable++) {
        gpio_set_level(config->enable[enable], 1);
        esp_rom_delay_us(ENABLE_GAP_US);
    }
    esp_err_t result = config->power ? config->power(config->context, true) : ESP_OK;
    set_line(panel, EPD_PARALLEL_LINE_START_VERTICAL, config->start_vertical, 1);
    if (config->slow_start_horizontal) {
        gpio_set_level(config->start_horizontal, 1);
    }
    return result != ESP_OK ? result : panel->failed ? ESP_FAIL : ESP_OK;
}

static esp_err_t parallel_draw(esp_lcd_panel_t *base, int x0, int y0, int x1, int y1, const void *pixels)
{
    epd_parallel_t *panel = __containerof(base, epd_parallel_t, base);
    const epd_parallel_config_t *config = &panel->config;
    if (x0 || y0 || x1 != config->width || y1 != config->height) {
        ESP_LOGE(TAG, "only whole %dx%d frames, not %d,%d-%d,%d", config->width, config->height, x0, y0, x1, y1);
        return ESP_ERR_INVALID_ARG;
    }
    panel->failed = false;
    esp_err_t result = supplies_on(panel);
    if (result == ESP_OK) {
        constant_frames(panel, EPD_WAVEFORM_DARKEN, config->clear_frames);
        constant_frames(panel, EPD_WAVEFORM_LIGHTEN, config->clear_frames);
        constant_frames(panel, EPD_WAVEFORM_NEUTRAL, 1);
        grey_frames(panel, pixels);
        constant_frames(panel, EPD_WAVEFORM_NEUTRAL, 1);
        result = panel->failed ? ESP_ERR_TIMEOUT : ESP_OK;
    }
    supplies_off(panel);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "refresh stopped (%s), supplies off", result == ESP_ERR_TIMEOUT ? "a row never left the bus" : "power");
    }
    return result;
}

static esp_err_t parallel_reset(esp_lcd_panel_t *base)
{
    (void) base;
    return ESP_OK;
}

/* Every line the driver owns starts low: no gate walk, no latch, no supply. */
static esp_err_t parallel_init(esp_lcd_panel_t *base)
{
    epd_parallel_t *panel = __containerof(base, epd_parallel_t, base);
    const epd_parallel_config_t *config = &panel->config;
    int lines[EPD_PARALLEL_ENABLES + 4] = {config->gate_clock, config->latch, config->start_vertical,
                                           config->slow_start_horizontal ? config->start_horizontal : -1};
    memcpy(lines + 4, config->enable, sizeof config->enable);
    for (int index = 0; index < 4 + config->enables; index++) {
        if (lines[index] < 0) {
            continue;
        }
        gpio_config_t output = {.pin_bit_mask = 1ULL << lines[index], .mode = GPIO_MODE_OUTPUT};
        ESP_RETURN_ON_ERROR(gpio_config(&output), TAG, "line %d", lines[index]);
        gpio_set_level(lines[index], 0);
    }
    return ESP_OK;
}

static void release(epd_parallel_t *panel)
{
    if (panel->io) {
        esp_lcd_panel_io_del(panel->io);
    }
    if (panel->bus) {
        esp_lcd_del_i80_bus(panel->bus);
    }
    heap_caps_free(panel->rows[0]);
    heap_caps_free(panel->rows[1]);
    free(panel);
}

static esp_err_t parallel_delete(esp_lcd_panel_t *base)
{
    release(__containerof(base, epd_parallel_t, base));
    return ESP_OK;
}

static esp_err_t parallel_mirror(esp_lcd_panel_t *base, bool x, bool y)
{
    (void) base;
    return x || y ? ESP_ERR_NOT_SUPPORTED : ESP_OK;   /* the glass's own mirror is board data, not a runtime choice */
}

static esp_err_t parallel_on_off(esp_lcd_panel_t *base, bool on)
{
    (void) base;
    (void) on;
    return ESP_OK;   /* the supplies are off between refreshes already */
}

static bool bus_usable(const epd_parallel_config_t *config)
{
    return (config->bus_width == 8 || config->bus_width == 16) && config->width > 0 && config->width % 4 == 0 && config->height > 0
           && config->pclk_hz > 0 && config->line_padding_clocks >= 0 && config->clock >= 0
           && (config->clock_fix || config->data_command >= 0);
}

static bool lines_usable(const epd_parallel_config_t *config)
{
    bool off_gpio = config->start_vertical < 0 || config->latch < 0;
    return config->gate_clock >= 0 && config->start_horizontal >= 0 && (!off_gpio || config->line)
           && config->enables >= 0 && config->enables <= EPD_PARALLEL_ENABLES;
}

static bool config_usable(const epd_parallel_config_t *config)
{
    return bus_usable(config) && lines_usable(config) && (config->matrix ? config->passes > 0 : config->passes == 0);
}

static esp_err_t open_bus(epd_parallel_t *panel)
{
    const epd_parallel_config_t *config = &panel->config;
    int padding_bytes = config->line_padding_clocks * config->bus_width / 8;
    panel->send_bytes = (size_t) (config->width / 4 + padding_bytes);
    int64_t clocks = (int64_t) panel->send_bytes * 8 / config->bus_width;
    panel->row_wait_us = (int) (2 * clocks * 1000000 / config->pclk_hz) + ROW_MARGIN_US;
    for (int index = 0; index < 2; index++) {
        panel->rows[index] = heap_caps_calloc(1, panel->send_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        ESP_RETURN_ON_FALSE(panel->rows[index], ESP_ERR_NO_MEM, TAG, "no DMA memory for a %u byte row", (unsigned) panel->send_bytes);
    }
    board_io_i80_bus_t bus = {.wr = config->clock, .dc = config->clock_fix ? config->start_horizontal : config->data_command,
                              .data = config->data, .data_width = config->bus_width, .max_transfer = panel->send_bytes + 4};
    ESP_RETURN_ON_ERROR(board_io_i80_bus_open(&bus, &panel->bus), TAG, "i80 bus");
    bool fix = config->clock_fix;   /* D/C low marks data, so the empty command word holds SPH high until the pixels start */
    esp_lcd_panel_io_i80_config_t io = {
        .cs_gpio_num = config->slow_start_horizontal || fix ? -1 : config->start_horizontal,
        .pclk_hz = (uint32_t) config->pclk_hz,
        .trans_queue_depth = 2,
        .on_color_trans_done = row_sent,
        .user_ctx = panel,
        .lcd_cmd_bits = fix ? config->bus_width : 0,
        .dc_levels = {.dc_idle_level = fix, .dc_cmd_level = fix, .dc_dummy_level = fix, .dc_data_level = !fix},
    };
    panel->command = fix ? 0 : -1;
    return esp_lcd_new_panel_io_i80(panel->bus, &io, &panel->io);
}

esp_err_t epd_parallel_new(const epd_parallel_config_t *config, esp_lcd_panel_handle_t *out)
{
    ESP_RETURN_ON_FALSE(config_usable(config), ESP_ERR_INVALID_ARG, TAG, "the board's parallel e-paper data is incomplete");
    epd_parallel_t *panel = calloc(1, sizeof *panel);
    ESP_RETURN_ON_FALSE(panel, ESP_ERR_NO_MEM, TAG, "no memory");
    panel->config = *config;
    if (!config->matrix) {
        panel->config.matrix = EPD_WAVEFORM_GREY;
        panel->config.passes = DEFAULT_PASSES;
    }
    if (!config->clear_frames) {
        panel->config.clear_frames = DEFAULT_CLEAR_FRAMES;
    }
    esp_err_t result = open_bus(panel);
    if (result != ESP_OK) {
        release(panel);
        return result;
    }
    panel->base = (esp_lcd_panel_t) {.reset = parallel_reset, .init = parallel_init, .del = parallel_delete,
                                     .draw_bitmap = parallel_draw, .mirror = parallel_mirror, .disp_on_off = parallel_on_off};
    *out = &panel->base;
    return ESP_OK;
}

#else

esp_err_t epd_parallel_new(const epd_parallel_config_t *config, esp_lcd_panel_handle_t *out)
{
    (void) config;
    (void) out;
    ESP_LOGE(TAG, "this chip has no i80 LCD peripheral");
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
