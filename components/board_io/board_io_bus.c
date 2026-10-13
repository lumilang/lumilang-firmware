/* @req HW-64. SPI and i80 panel buses: the same bus and panel IO whichever firmware asks. */
#include "board_io_display.h"
#include "driver/spi_master.h"

/* ------------------------------------------------------------------ SPI --- */

esp_err_t board_io_spi_bus_open(const board_io_spi_bus_t *bus)
{
    spi_bus_config_t config = {
        .sclk_io_num = bus->sclk,
        .mosi_io_num = bus->mosi,
        .miso_io_num = bus->miso,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = (int) bus->max_transfer,
    };
    return spi_bus_initialize(SPI2_HOST, &config, SPI_DMA_CH_AUTO);
}

void board_io_spi_bus_close(void)
{
    spi_bus_free(SPI2_HOST);
}

esp_err_t board_io_spi_io_open(const board_io_spi_io_t *config, esp_lcd_panel_io_handle_t *io)
{
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = config->dc,
        .cs_gpio_num = config->cs,
        .pclk_hz = config->pclk_hz,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = config->queue_depth,
        .on_color_trans_done = config->on_done,
    };
    return esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t) SPI2_HOST, &io_config, io);
}

/* ------------------------------------------------------------------ i80 --- */

#if SOC_LCD_I80_SUPPORTED
esp_err_t board_io_i80_bus_open(const board_io_i80_bus_t *config, esp_lcd_i80_bus_handle_t *bus)
{
    esp_lcd_i80_bus_config_t bus_config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .dc_gpio_num = config->dc,
        .wr_gpio_num = config->wr,
        .bus_width = (size_t) config->data_width,
        .max_transfer_bytes = config->max_transfer,
    };
    for (int pin_index = 0; pin_index < config->data_width; pin_index++) {
        bus_config.data_gpio_nums[pin_index] = config->data[pin_index];
    }
    return esp_lcd_new_i80_bus(&bus_config, bus);
}

esp_err_t board_io_i80_io_open(esp_lcd_i80_bus_handle_t bus, const board_io_i80_io_t *config,
                               esp_lcd_panel_io_handle_t *io)
{
    esp_lcd_panel_io_i80_config_t io_config = {
        .cs_gpio_num = config->cs,
        .pclk_hz = config->pclk_hz,
        .trans_queue_depth = config->queue_depth,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_levels = {.dc_idle_level = 0, .dc_cmd_level = config->dc_data_low ? 1 : 0,
                      .dc_dummy_level = 0, .dc_data_level = config->dc_data_low ? 0 : 1},
        .flags.swap_color_bytes = config->swap_bytes,
        .flags.pclk_active_neg = config->pclk_neg,
        .on_color_trans_done = config->on_done,
    };
    return esp_lcd_new_panel_io_i80(bus, &io_config, io);
}
#endif
