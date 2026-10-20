/* @req HW-97. See lcd_trace.h. The init rows are stand-ins, not the vendor tables: they pin which driver is built and
 * that its init reaches the io in order. */
#include "lcd_trace.h"

#include <stdarg.h>

#define TRACE_BYTES 16384

static char s_text[TRACE_BYTES];
static size_t s_used;
static int s_draw_count, s_draw_window[4];

void lcd_trace_reset(void)
{
    s_used = 0;
    s_text[0] = '\0';
    s_draw_count = 0;
}

static void append(const char *format, va_list args)
{
    int wrote = vsnprintf(s_text + s_used, TRACE_BYTES - s_used, format, args);
    s_used = wrote < 0 || s_used + (size_t) wrote >= TRACE_BYTES ? TRACE_BYTES - 1 : s_used + (size_t) wrote;
}

static void flush_draws(void)
{
    if (s_draw_count > 0) {
        int count = s_draw_count;
        s_draw_count = 0;
        lcd_trace_line("draw_bitmap first=%d,%d,%d,%d count=%d", s_draw_window[0], s_draw_window[1], s_draw_window[2],
                       s_draw_window[3], count);
    }
}

void lcd_trace_line(const char *format, ...)
{
    flush_draws();
    va_list args;
    va_start(args, format);
    append(format, args);
    va_end(args);
    if (s_used < TRACE_BYTES - 2) {
        s_text[s_used++] = '\n';
        s_text[s_used] = '\0';
    }
}

void lcd_trace_draw(int x0, int y0, int x1, int y1)
{
    if (s_draw_count++ == 0) {
        s_draw_window[0] = x0;
        s_draw_window[1] = y0;
        s_draw_window[2] = x1;
        s_draw_window[3] = y1;
    }
}

const char *lcd_trace_text(void)
{
    flush_draws();
    return s_text;
}

void lcd_trace_spi_bus(const spi_bus_config_t *config)
{
    if (config->flags & SPICOMMON_BUSFLAG_QUAD) {
        lcd_trace_line("spi_bus sclk=%d quad=%d,%d,%d,%d", config->sclk_io_num, config->data0_io_num,
                       config->data1_io_num, config->data2_io_num, config->data3_io_num);
        return;
    }
    lcd_trace_line("spi_bus sclk=%d mosi=%d miso=%d", config->sclk_io_num, config->mosi_io_num, config->miso_io_num);
}

void lcd_trace_io_spi(const esp_lcd_panel_io_spi_config_t *config)
{
    lcd_trace_line("io_spi cs=%d dc=%d pclk_hz=%u queue=%u mode=%d cmd_bits=%d param_bits=%d quad=%d done=%d",
                   config->cs_gpio_num, config->dc_gpio_num, config->pclk_hz, (unsigned) config->trans_queue_depth,
                   config->spi_mode, config->lcd_cmd_bits, config->lcd_param_bits, config->flags.quad_mode,
                   config->on_color_trans_done != NULL);
}

void lcd_trace_i80_bus(const esp_lcd_i80_bus_config_t *config)
{
    char pins[160] = "";
    for (size_t pin_index = 0; pin_index < config->bus_width; pin_index++) {
        size_t used = strlen(pins);
        snprintf(pins + used, sizeof pins - used, "%s%d", used ? "," : "", config->data_gpio_nums[pin_index]);
    }
    lcd_trace_line("i80_bus wr=%d dc=%d width=%u data=%s", config->wr_gpio_num, config->dc_gpio_num,
                   (unsigned) config->bus_width, pins);
}

void lcd_trace_io_i80(const esp_lcd_panel_io_i80_config_t *config)
{
    lcd_trace_line("io_i80 cs=%d pclk_hz=%u queue=%u cmd_bits=%d param_bits=%d dc_cmd_level=%u dc_data_level=%u "
                   "swap_bytes=%u pclk_neg=%u done=%d", config->cs_gpio_num, config->pclk_hz,
                   (unsigned) config->trans_queue_depth, config->lcd_cmd_bits, config->lcd_param_bits,
                   config->dc_levels.dc_cmd_level, config->dc_levels.dc_data_level, config->flags.swap_color_bytes,
                   config->flags.pclk_active_neg, config->on_color_trans_done != NULL);
}

void lcd_trace_rgb(const esp_lcd_rgb_panel_config_t *config)
{
    const esp_lcd_rgb_timing_t *timing = &config->timings;
    char pins[120] = "";
    for (int pin_index = 0; pin_index < 16; pin_index++) {
        size_t used = strlen(pins);
        snprintf(pins + used, sizeof pins - used, "%s%d", used ? "," : "", config->data_gpio_nums[pin_index]);
    }
    lcd_trace_line("rgb_panel pclk_hz=%u res=%ux%u hsync=%u,%u,%u vsync=%u,%u,%u idle_low=%u,%u de_idle_high=%u "
                   "pclk_neg=%u fbs=%u bounce_px=%u fb_in_psram=%u", timing->pclk_hz, timing->h_res, timing->v_res,
                   timing->hsync_pulse_width, timing->hsync_back_porch, timing->hsync_front_porch,
                   timing->vsync_pulse_width, timing->vsync_back_porch, timing->vsync_front_porch,
                   timing->flags.hsync_idle_low, timing->flags.vsync_idle_low, timing->flags.de_idle_high,
                   timing->flags.pclk_active_neg, (unsigned) config->num_fbs, (unsigned) config->bounce_buffer_size_px,
                   config->flags.fb_in_psram);
    lcd_trace_line("rgb_pins hsync=%d vsync=%d de=%d pclk=%d data=%s", config->hsync_gpio_num, config->vsync_gpio_num,
                   config->de_gpio_num, config->pclk_gpio_num, pins);
}

void lcd_trace_panel_new(const char *driver, const esp_lcd_panel_dev_config_t *config, int quad, int buffer)
{
    lcd_trace_line("panel_new driver=%s reset=%d bgr=%d bits=%u quad=%d buffer=%d", driver, config->reset_gpio_num,
                   config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR, config->bits_per_pixel, quad, buffer);
}

static const struct {
    const char *driver;
    int command;
    int count;
    uint8_t bytes[4];
} INIT_ROWS[] = {
    {"ili9341", 0xCF, 3, {0x00, 0xC1, 0x30}}, {"ili9341", 0xC0, 1, {0x23}},
    {"ili9488", 0xE0, 4, {0x00, 0x03, 0x09, 0x08}}, {"ili9488", 0xC0, 2, {0x17, 0x15}},
    {"gc9a01", 0xEF, 0, {0}}, {"gc9a01", 0xEB, 1, {0x14}},
    {"st7789", 0xB2, 4, {0x0C, 0x0C, 0x00, 0x33}}, {"st7789", 0xB7, 1, {0x35}},
    {"st7796", 0xF0, 1, {0xC3}}, {"st7796", 0xB4, 1, {0x01}},
    {"st7735", 0xB1, 3, {0x01, 0x2C, 0x2D}}, {"st7735", 0xC0, 3, {0xA2, 0x02, 0x84}},
    {"hx8357d", 0xB9, 3, {0xFF, 0x83, 0x57}}, {"hx8357d", 0xCC, 1, {0x05}},
    {"ssd1351", 0xFD, 1, {0x12}}, {"ssd1351", 0xB3, 1, {0xF1}},
    {"gc9107", 0xB0, 1, {0xC0}}, {"gc9107", 0xB2, 1, {0x2F}},
    {"ssd1963", 0xE2, 3, {0x23, 0x02, 0x54}}, {"ssd1963", 0xB0, 4, {0x20, 0x00, 0x03, 0x1F}},
    {"axs15231b", 0xBB, 1, {0x5A}}, {"sh8601", 0xFE, 1, {0x20}}, {"co5300", 0xFE, 1, {0x00}},
};

void lcd_trace_panel_init(const char *driver, bool bgr)
{
    lcd_trace_line("tx_param 0x11");
    for (size_t row = 0; row < sizeof INIT_ROWS / sizeof INIT_ROWS[0]; row++) {
        if (strcmp(INIT_ROWS[row].driver, driver)) {
            continue;
        }
        char bytes[16] = "";
        for (int byte_index = 0; byte_index < INIT_ROWS[row].count; byte_index++) {
            size_t used = strlen(bytes);
            snprintf(bytes + used, sizeof bytes - used, " %02X", INIT_ROWS[row].bytes[byte_index]);
        }
        lcd_trace_line("tx_param 0x%02X%s", INIT_ROWS[row].command, bytes);
    }
    lcd_trace_line("tx_param 0x36 %02X", bgr ? 0x08 : 0x00);
}

esp_lcd_panel_dev_config_t lcd_trace_dcs_device(const dcs_panel_config_t *config)
{
    return (esp_lcd_panel_dev_config_t){.reset_gpio_num = config->reset_gpio, .bits_per_pixel = 16,
                                        .rgb_ele_order = config->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB};
}
