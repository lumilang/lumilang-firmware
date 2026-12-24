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
#if BOARD_IO_WITH_IT8951
        .lcd_cmd_bits = config->command_bits ? config->command_bits : 8,
#else
        .lcd_cmd_bits = 8,
#endif
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = config->queue_depth,
        .on_color_trans_done = config->on_done,
    };
#if BOARD_IO_WITH_SSD1677
    if (config->read_back) {   /* half duplex on MOSI, slow enough to read */
        io_config.flags.sio_mode = 1;
        io_config.pclk_hz = config->pclk_hz < BOARD_IO_SPI_READ_HZ ? config->pclk_hz : BOARD_IO_SPI_READ_HZ;
    }
#endif
    return esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t) SPI2_HOST, &io_config, io);
}

/* ----------------------------------------------------------------- QSPI --- */

esp_err_t board_io_qspi_bus_open(const board_io_qspi_bus_t *bus)
{
    spi_bus_config_t config = {
        .sclk_io_num = bus->sclk,
        .data0_io_num = bus->data[0],
        .data1_io_num = bus->data[1],
        .data2_io_num = bus->data[2],
        .data3_io_num = bus->data[3],
        .max_transfer_sz = (int) bus->max_transfer,
        .flags = SPICOMMON_BUSFLAG_QUAD,
    };
    return spi_bus_initialize(SPI2_HOST, &config, SPI_DMA_CH_AUTO);
}

esp_err_t board_io_qspi_io_open(const board_io_qspi_io_t *config, esp_lcd_panel_io_handle_t *io)
{
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = config->cs,
        .dc_gpio_num = -1,
        .spi_mode = config->spi_mode,
        .pclk_hz = config->pclk_hz,
        .trans_queue_depth = config->queue_depth,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags.quad_mode = true,
    };
    return esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t) SPI2_HOST, &io_config, io);
}

int board_io_qspi_mode(board_io_panel_kind_t kind)
{
    return kind == BOARD_IO_PANEL_AXS15231B ? 3 : 0;
}

bool board_io_even_windows(board_io_panel_kind_t kind)
{
    return kind == BOARD_IO_PANEL_SH8601 || kind == BOARD_IO_PANEL_CO5300;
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
