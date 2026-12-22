/* @req HW-64 @req HW-97. The SPI, i80, QSPI and e-paper controller drivers, one table row each; a row's switch off drops its code. */
#include "sdkconfig.h"
#include "board_io_caps.h"
#include "board_io_display.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#if CONFIG_BOARD_IO_DRIVER_SSD1683 || CONFIG_BOARD_IO_DRIVER_UC8179 || CONFIG_BOARD_IO_DRIVER_SSD1677
#include "epd_panel.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_ILI9341
#include "esp_lcd_ili9341.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_ILI9488
#include "esp_lcd_ili9488.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_ST7789
#include "esp_lcd_panel_st7789.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_ST7796
#include "esp_lcd_st7796.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_GC9A01
#include "esp_lcd_gc9a01.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_ST7735
#include "esp_lcd_st7735.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_HX8357D || CONFIG_BOARD_IO_DRIVER_SSD1963 || CONFIG_BOARD_IO_DRIVER_SSD1351 || CONFIG_BOARD_IO_DRIVER_GC9107
#include "board_io_sequences.h"
#include "dcs_panel.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_AXS15231B
#include "esp_lcd_axs15231b.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_SH8601
#include "esp_lcd_sh8601.h"
#endif
#if CONFIG_BOARD_IO_DRIVER_CO5300
#include "esp_lcd_co5300.h"
#endif

static inline esp_lcd_panel_dev_config_t device_config(const board_io_panel_args_t *args)
{
    return (esp_lcd_panel_dev_config_t) {
        .reset_gpio_num = args->reset_gpio,
        .rgb_ele_order = args->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .flags.reset_active_high = false,
    };
}

#if CONFIG_BOARD_IO_DRIVER_ILI9341
static esp_err_t create_ili9341(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_ili9341(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_ILI9488
static esp_err_t create_ili9488(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_ili9488(args->io, &device, args->buffer_pixels, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_ST7789
static esp_err_t create_st7789(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_st7789(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_ST7796
static esp_err_t create_st7796(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_st7796(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_GC9A01
/* @req HW-32. The component's own init (Apache-2.0); INVON comes from the board's `invert`. */
static esp_err_t create_gc9a01(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_gc9a01(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_ST7735
/* @req HW-65. The driver's own default init; the panel restates `invert` and MADCTL after it. */
static esp_err_t create_st7735(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_log_level_set("st7735", ESP_LOG_WARN);   /* the driver logs each init command at INFO, which the broker gets */
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_st7735(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_HX8357D || CONFIG_BOARD_IO_DRIVER_SSD1963 || CONFIG_BOARD_IO_DRIVER_SSD1351 || CONFIG_BOARD_IO_DRIVER_GC9107
/* @req HW-165 @req HW-167 @req HW-168 @req HW-170. A controller of board_io_sequences.c through dcs_panel.c; unseen on glass. */
static esp_err_t create_from_sequence(board_io_panel_kind_t kind, const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    const board_io_sequence_t *sequence = board_io_sequence(kind);
    dcs_panel_config_t config = {.dialect = kind == BOARD_IO_PANEL_SSD1351 ? DCS_DIALECT_SSD1351 : DCS_DIALECT_MIPI, .reset_gpio = args->reset_gpio, .bgr = args->bgr, .init = sequence->commands, .init_count = sequence->count};
    return dcs_panel_new(args->io, &config, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_HX8357D
static esp_err_t create_hx8357d(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    return create_from_sequence(BOARD_IO_PANEL_HX8357D, args, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_GC9107
static esp_err_t create_gc9107(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    return create_from_sequence(BOARD_IO_PANEL_GC9107, args, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_SSD1351
static esp_err_t create_ssd1351(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    return create_from_sequence(BOARD_IO_PANEL_SSD1351, args, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_SSD1963
static esp_err_t create_ssd1963(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    return create_from_sequence(BOARD_IO_PANEL_SSD1963, args, out);
}
#endif

/* @req HW-68. QSPI controllers, each with its driver's own default init: the vendor config says which interface. */
#if CONFIG_BOARD_IO_DRIVER_AXS15231B
static esp_err_t create_axs15231b(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    axs15231b_vendor_config_t vendor = {.flags.use_qspi_interface = args->quad};
    esp_lcd_panel_dev_config_t device = device_config(args);
    device.vendor_config = &vendor;
    return esp_lcd_new_panel_axs15231b(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_SH8601
static esp_err_t create_sh8601(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    sh8601_vendor_config_t vendor = {.flags.use_qspi_interface = args->quad};
    esp_lcd_panel_dev_config_t device = device_config(args);
    device.vendor_config = &vendor;
    return esp_lcd_new_panel_sh8601(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_CO5300
static esp_err_t create_co5300(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    co5300_vendor_config_t vendor = {.flags.use_qspi_interface = args->quad};
    esp_lcd_panel_dev_config_t device = device_config(args);
    device.vendor_config = &vendor;
    return esp_lcd_new_panel_co5300(args->io, &device, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_SSD1683 || CONFIG_BOARD_IO_DRIVER_UC8179 || CONFIG_BOARD_IO_DRIVER_SSD1677
/* @req HW-23. An e-paper's own driver (epd_panel.c) over the SPI io; it settles on BUSY, not on the transfer. */
static esp_err_t create_epd(epd_controller_t controller, const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    epd_panel_config_t config = {.controller = controller, .rst = args->reset_gpio, .busy = args->busy_gpio,
                                 .width = args->width, .height = args->height, .colour = args->colour};
    return epd_panel_new(args->io, &config, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_SSD1683
static esp_err_t create_ssd1683(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    return create_epd(EPD_SSD1683, args, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_UC8179
static esp_err_t create_uc8179(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    return create_epd(EPD_UC8179, args, out);
}
#endif

#if CONFIG_BOARD_IO_DRIVER_SSD1677
/* @req HW-205. SSD1677 or SSD2677, by the chip id; the io is 3-wire (board_io_spi_io_reads_back). */
static esp_err_t create_ssd1677(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    return create_epd(EPD_SSD1677, args, out);
}
#endif

/* @req HW-97. A row here, its switch in Kconfig (test_board_io.py holds the two together). */
static const board_io_panel_driver_t DRIVERS[] = {
#if CONFIG_BOARD_IO_DRIVER_ILI9341
    {BOARD_IO_PANEL_ILI9341, BOARD_IO_BUS_SPI | BOARD_IO_BUS_I80, create_ili9341},
#endif
/* ILI9488 stays off SPI: the driver sets 16 bits a pixel, which SPI does not take (display-fleet#2548). */
#if CONFIG_BOARD_IO_DRIVER_ILI9488
    {BOARD_IO_PANEL_ILI9488, BOARD_IO_BUS_I80, create_ili9488},
#endif
#if CONFIG_BOARD_IO_DRIVER_GC9A01
    {BOARD_IO_PANEL_GC9A01, BOARD_IO_BUS_SPI | BOARD_IO_BUS_I80, create_gc9a01},
#endif
#if CONFIG_BOARD_IO_DRIVER_ST7789
    {BOARD_IO_PANEL_ST7789, BOARD_IO_BUS_SPI | BOARD_IO_BUS_I80, create_st7789},
#endif
#if CONFIG_BOARD_IO_DRIVER_ST7796
    {BOARD_IO_PANEL_ST7796, BOARD_IO_BUS_SPI | BOARD_IO_BUS_I80, create_st7796},
#endif
#if CONFIG_BOARD_IO_DRIVER_SSD1683
    {BOARD_IO_PANEL_SSD1683, BOARD_IO_BUS_EPD, create_ssd1683},
#endif
#if CONFIG_BOARD_IO_DRIVER_UC8179
    {BOARD_IO_PANEL_UC8179, BOARD_IO_BUS_EPD, create_uc8179},
#endif
#if CONFIG_BOARD_IO_DRIVER_SSD1677
    {BOARD_IO_PANEL_SSD1677, BOARD_IO_BUS_EPD, create_ssd1677},
#endif
#if CONFIG_BOARD_IO_DRIVER_AXS15231B
    {BOARD_IO_PANEL_AXS15231B, BOARD_IO_BUS_QSPI, create_axs15231b},
#endif
#if CONFIG_BOARD_IO_DRIVER_SH8601
    {BOARD_IO_PANEL_SH8601, BOARD_IO_BUS_QSPI, create_sh8601},
#endif
#if CONFIG_BOARD_IO_DRIVER_CO5300
    {BOARD_IO_PANEL_CO5300, BOARD_IO_BUS_QSPI, create_co5300},
#endif
#if CONFIG_BOARD_IO_DRIVER_ST7735
    {BOARD_IO_PANEL_ST7735, BOARD_IO_BUS_SPI, create_st7735},
#endif
#if CONFIG_BOARD_IO_DRIVER_HX8357D
    {BOARD_IO_PANEL_HX8357D, BOARD_IO_BUS_SPI, create_hx8357d},
#endif
#if CONFIG_BOARD_IO_DRIVER_GC9107
    {BOARD_IO_PANEL_GC9107, BOARD_IO_BUS_SPI, create_gc9107},
#endif
#if CONFIG_BOARD_IO_DRIVER_SSD1351
    {BOARD_IO_PANEL_SSD1351, BOARD_IO_BUS_SPI, create_ssd1351},
#endif
#if CONFIG_BOARD_IO_DRIVER_SSD1963
    {BOARD_IO_PANEL_SSD1963, BOARD_IO_BUS_I80, create_ssd1963},
#endif
};
#define DRIVER_COUNT ((int) (sizeof DRIVERS / sizeof DRIVERS[0]))

const board_io_panel_driver_t *board_io_panel_driver(board_io_panel_kind_t kind)
{
    for (int entry = 0; entry < DRIVER_COUNT; entry++) {
        if (DRIVERS[entry].kind == kind) {
            return &DRIVERS[entry];
        }
    }
    return NULL;
}

esp_err_t board_io_screen_start(esp_lcd_panel_handle_t panel, const board_io_screen_start_t *start)
{
    esp_err_t first = esp_lcd_panel_reset(panel);
    esp_err_t result = esp_lcd_panel_init(panel);
    first = first ? first : result;
    if (start->set_swap_axes) {
        result = esp_lcd_panel_swap_xy(panel, start->swap_axes);
        first = first ? first : result;
    }
    if (start->gap_x || start->gap_y) {
        result = esp_lcd_panel_set_gap(panel, start->gap_x, start->gap_y);
        first = first ? first : result;
    }
    if (start->set_invert) {
        result = esp_lcd_panel_invert_color(panel, start->invert);
        first = first ? first : result;
    }
    if (start->set_mirror) {
        result = esp_lcd_panel_mirror(panel, start->mirror_x, start->mirror_y);
        first = first ? first : result;
    }
    result = esp_lcd_panel_disp_on_off(panel, true);
    return first ? first : result;
}

board_io_lcd_choice_t board_io_lcd_choose(const char *controller, board_io_panel_kind_t *kind)
{
    board_io_panel_kind_t carried[DRIVER_COUNT + 1];   /* + 1: an image may turn every row off */
    for (int entry = 0; entry < DRIVER_COUNT; entry++) {
        carried[entry] = DRIVERS[entry].kind;
    }
    board_io_lcd_choice_t choice = board_io_lcd_choice(controller, carried, DRIVER_COUNT, kind);
    if (choice != BOARD_IO_LCD_REFUSED && !board_io_panel_driver(*kind)) {   /* a fallthrough with ILI9341 off */
        *kind = BOARD_IO_PANEL_UNKNOWN;
        return BOARD_IO_LCD_REFUSED;
    }
    return choice;
}

/* @req HW-157. A table row's bus flags as the bits of a setup line's `bus`; an e-paper is driven over SPI. */
static unsigned line_buses(unsigned flags)
{
    return ((flags & (BOARD_IO_BUS_SPI | BOARD_IO_BUS_EPD)) ? 1u << BOARD_IO_LINE_BUS_SPI : 0)
           | ((flags & BOARD_IO_BUS_I80) ? 1u << BOARD_IO_LINE_BUS_I80 : 0)
           | ((flags & BOARD_IO_BUS_QSPI) ? 1u << BOARD_IO_LINE_BUS_QSPI : 0);
}

_Static_assert(DRIVER_COUNT <= BOARD_IO_CAPS_DRIVERS_MAX, "board_io_caps_t holds fewer rows than the driver table");

void board_io_caps_here(board_io_caps_t *caps)
{
    caps->buses = 1u << BOARD_IO_LINE_BUS_SPI;
#if SOC_LCD_I80_SUPPORTED
    caps->buses |= 1u << BOARD_IO_LINE_BUS_I80;
#endif
#if SOC_LCD_RGB_SUPPORTED
    caps->buses |= 1u << BOARD_IO_LINE_BUS_RGB;
#endif
#if SOC_MIPI_DSI_SUPPORTED
    caps->buses |= 1u << BOARD_IO_LINE_BUS_DSI;
#endif
#if CONFIG_BOARD_IO_BUS_QSPI
    caps->buses |= 1u << BOARD_IO_LINE_BUS_QSPI;
#endif
    caps->driver_count = DRIVER_COUNT;
    for (int entry = 0; entry < DRIVER_COUNT; entry++) {
        caps->drivers[entry].kind = DRIVERS[entry].kind;
        caps->drivers[entry].buses = line_buses(DRIVERS[entry].buses);
    }
}
