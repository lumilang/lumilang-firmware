/* @req HW-40 @req HW-66 @req HW-87. See board_io_touch_spi.h. */
#include "board_io_touch_spi.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_rom_sys.h"

#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if CONFIG_BOARD_IO_TOUCH_SPI
#include "esp_lcd_touch_stmpe610.h"
#include "esp_lcd_touch_xpt2046.h"
#endif

/* The CrowPanel 2.4 board file's touch.timing.freq_hz, from Elecrow's TFT_eSPI setup; the datasheet's DCLK ceiling is 2.5 MHz. */
#define XPT2046_SPI_HZ 600000

/* Power-down mode 00: PENIRQ stays on. */
enum { COMMAND_Z1 = 0xB0, COMMAND_Z2 = 0xC0, COMMAND_X = 0xD0, COMMAND_Y = 0x90 };

/* The host the touch is on: the display's, or SPI3_HOST opened on the touch chip's own pins. No DMA: a reading is three bytes. */
static esp_err_t touch_host(const board_io_touch_spi_bus_t *own_bus, spi_host_device_t *host)
{
    *host = SPI2_HOST;
    if (!own_bus) {
        return ESP_OK;
    }
#if CONFIG_BOARD_IO_TOUCH_SPI && SOC_SPI_PERIPH_NUM > 2
    *host = SPI3_HOST;
    const spi_bus_config_t pins = {.sclk_io_num = own_bus->clock, .mosi_io_num = own_bus->data_out, .miso_io_num = own_bus->data_in,
                                   .quadwp_io_num = -1, .quadhd_io_num = -1};
    return spi_bus_initialize(SPI3_HOST, &pins, SPI_DMA_DISABLED);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t board_io_touch_open_spi(board_io_touch_kind_t kind, const board_io_touch_spi_t *config, esp_lcd_touch_handle_t *touch,
                                  esp_lcd_panel_io_handle_t *io)
{
    esp_lcd_panel_io_spi_config_t io_config;
    esp_err_t (*create)(esp_lcd_panel_io_handle_t, const esp_lcd_touch_config_t *, esp_lcd_touch_handle_t *);
    switch (kind) {
#if CONFIG_BOARD_IO_TOUCH_SPI
    case BOARD_IO_TOUCH_XPT2046:
        io_config = (esp_lcd_panel_io_spi_config_t) ESP_LCD_TOUCH_IO_SPI_XPT2046_CONFIG(config->chip_select);
        io_config.pclk_hz = XPT2046_SPI_HZ;
        create = esp_lcd_touch_new_spi_xpt2046;
        break;
    case BOARD_IO_TOUCH_STMPE610:   /* scales from its own fixed raw range (150-3800): no tap fit */
        io_config = (esp_lcd_panel_io_spi_config_t) ESP_LCD_TOUCH_IO_SPI_STMPE610_CONFIG(config->chip_select);
        create = esp_lcd_touch_new_spi_stmpe610;
        break;
#endif
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
    spi_host_device_t host;
    esp_err_t error = touch_host(config->own_bus, &host);
    if (error != ESP_OK) {
        return error;
    }
    esp_lcd_panel_io_handle_t device = NULL;
    error = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t) host, &io_config, &device);
    esp_lcd_touch_config_t touch_config = {
        .x_max = (uint16_t) config->x_max,
        .y_max = (uint16_t) config->y_max,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,   /* polled, as every touch here */
        .process_coordinates = config->process_coordinates,
        .flags = {.swap_xy = config->swap_xy, .mirror_x = config->mirror_x, .mirror_y = config->mirror_y},
    };
    if (error == ESP_OK) {
        error = create(device, &touch_config, touch);
        if (error != ESP_OK) {
            esp_lcd_panel_io_del(device);
            device = NULL;
        }
    }
    if (error != ESP_OK && config->own_bus) {
        spi_bus_free(host);
    }
    if (io) {
        *io = device;
    }
    return error;
}

bool board_io_xpt2046_attach(board_io_xpt2046_t *wire)
{
    wire->device = NULL;
    if (wire->clock >= 0) {
        return true;
    }
    spi_device_interface_config_t device = {.clock_speed_hz = BOARD_IO_XPT2046_PROBE_HZ, .mode = 0,
                                            .spics_io_num = wire->chip_select, .queue_size = 1};
    return spi_bus_add_device(SPI2_HOST, &device, &wire->device) == ESP_OK;
}

void board_io_xpt2046_detach(board_io_xpt2046_t *wire)
{
    if (wire->device) {
        spi_bus_remove_device(wire->device);
        wire->device = NULL;
    }
}

/* Mode 0 by hand: out on the low clock, in on the rise - the XPT2046 shifts out on the fall. */
static void bit_banged(const board_io_xpt2046_t *wire, uint8_t command, uint8_t in[3])
{
    gpio_set_level(wire->chip_select, 0);
    for (int bit = 0; bit < 24; bit++) {
        gpio_set_level(wire->data_out, bit < 8 && (command >> (7 - bit) & 1));
        esp_rom_delay_us(1);
        gpio_set_level(wire->clock, 1);
        in[bit / 8] |= (uint8_t) (gpio_get_level(wire->data_in) << (7 - bit % 8));
        esp_rom_delay_us(1);
        gpio_set_level(wire->clock, 0);
    }
    gpio_set_level(wire->chip_select, 1);
}

/* One conversion as 12 bits, or -1 when the bus refused. */
static int convert(const board_io_xpt2046_t *wire, uint8_t command)
{
    uint8_t in[3] = {0, 0, 0};
    if (wire->clock >= 0) {
        bit_banged(wire, command, in);
    } else {
        spi_transaction_t transaction = {.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA, .length = 24,
                                         .tx_data = {command}};
        if (!wire->device || spi_device_transmit(wire->device, &transaction) != ESP_OK) {
            return -1;
        }
        memcpy(in, transaction.rx_data, 3);
    }
    return (in[1] << 8 | in[2]) >> 3 & 0x0FFF;
}

void board_io_xpt2046_sample(const board_io_xpt2046_t *wire, board_io_xpt2046_sample_t *sample)
{
    sample->z1 = convert(wire, COMMAND_Z1);
    sample->z2 = convert(wire, COMMAND_Z2);
    (void) convert(wire, COMMAND_X);
    sample->x = convert(wire, COMMAND_X);
    sample->y = convert(wire, COMMAND_Y);
}
