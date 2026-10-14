/* @req HW-64. The SPI and i80 controller drivers, each behind one constructor an image links only if it names it. */
#include "board_io_display.h"
#include "esp_lcd_gc9a01.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_ili9488.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_st7735.h"
#include "esp_log.h"
#if __has_include("esp_lcd_st7796.h")
#include "esp_lcd_st7796.h"
#endif
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_sh8601.h"

const board_io_panel_driver_t *board_io_panel_driver(const board_io_panel_driver_t *drivers, int count,
                                                     board_io_panel_kind_t kind)
{
    for (int entry = 0; entry < count; entry++) {
        if (drivers[entry].kind == kind) {
            return &drivers[entry];
        }
    }
    return NULL;
}

static esp_lcd_panel_dev_config_t device_config(const board_io_panel_args_t *args)
{
    return (esp_lcd_panel_dev_config_t) {
        .reset_gpio_num = args->reset_gpio,
        .rgb_ele_order = args->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .flags.reset_active_high = false,
    };
}

esp_err_t board_io_create_ili9341(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_ili9341(args->io, &device, out);
}

esp_err_t board_io_create_ili9488(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_ili9488(args->io, &device, args->buffer_pixels, out);
}

esp_err_t board_io_create_ili9488_ips(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_ili9488_ips(args->io, &device, args->buffer_pixels, out);
}

esp_err_t board_io_create_st7789(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_st7789(args->io, &device, out);
}

#if __has_include("esp_lcd_st7796.h")
esp_err_t board_io_create_st7796(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_st7796(args->io, &device, out);
}
#endif

/* @req HW-32. The component's own init (Apache-2.0); INVON comes from the board's `invert`. */
esp_err_t board_io_create_gc9a01(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_gc9a01(args->io, &device, out);
}

/* @req HW-65. The driver's own default init; the panel restates `invert` and MADCTL after it. */
esp_err_t board_io_create_st7735(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    esp_log_level_set("st7735", ESP_LOG_WARN);   /* the driver logs each init command at INFO, which the broker gets */
    esp_lcd_panel_dev_config_t device = device_config(args);
    return esp_lcd_new_panel_st7735(args->io, &device, out);
}

/* @req HW-68. QSPI controllers: the vendor config says which interface; NULL init uses the driver's own. */
esp_err_t board_io_create_axs15231b(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    axs15231b_vendor_config_t vendor = {.flags.use_qspi_interface = args->quad};
    esp_lcd_panel_dev_config_t device = device_config(args);
    device.vendor_config = &vendor;
    return esp_lcd_new_panel_axs15231b(args->io, &device, out);
}

esp_err_t board_io_create_sh8601(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    sh8601_vendor_config_t vendor = {.flags.use_qspi_interface = args->quad};
    esp_lcd_panel_dev_config_t device = device_config(args);
    device.vendor_config = &vendor;
    return esp_lcd_new_panel_sh8601(args->io, &device, out);
}

esp_err_t board_io_create_co5300(const board_io_panel_args_t *args, esp_lcd_panel_handle_t *out)
{
    co5300_vendor_config_t vendor = {.flags.use_qspi_interface = args->quad};
    esp_lcd_panel_dev_config_t device = device_config(args);
    device.vendor_config = &vendor;
    return esp_lcd_new_panel_co5300(args->io, &device, out);
}
