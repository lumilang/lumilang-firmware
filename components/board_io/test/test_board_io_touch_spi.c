/* @req HW-281. board_io_touch_open_spi's bus: the display's SPI2_HOST, or SPI3_HOST opened on the touch chip's own pins, which is
 * freed again when anything after it fails. Built by test_board_io.py against the ESP-IDF stubs in probe/test/host/idf. */
#include "board_io_check.h"
#include "board_io_touch_spi.h"
#include "esp_lcd_touch_stmpe610.h"
#include "esp_lcd_touch_xpt2046.h"

static struct {
    int opened, freed, deleted, device_host, chip_select;
    spi_bus_config_t pins;
    spi_host_device_t bus_host;
    spi_dma_chan_t dma;
    esp_err_t bus_answer, device_answer, part_answer;
} seen;

esp_err_t spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *config, spi_dma_chan_t dma)
{
    seen.opened++;
    seen.bus_host = host;
    seen.pins = *config;
    seen.dma = dma;
    return seen.bus_answer;
}

esp_err_t spi_bus_free(spi_host_device_t host)
{
    seen.freed += host == seen.bus_host ? 1 : 100;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus, const esp_lcd_panel_io_spi_config_t *config,
                                   esp_lcd_panel_io_handle_t *out)
{
    static int device;
    seen.device_host = (int) (intptr_t) bus;
    seen.chip_select = config->cs_gpio_num;
    *out = seen.device_answer == ESP_OK ? (esp_lcd_panel_io_handle_t) &device : NULL;
    return seen.device_answer;
}

esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io) { seen.deleted += io != NULL; return ESP_OK; }
esp_err_t esp_lcd_touch_new_spi_xpt2046(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *out)
{
    (void) io; (void) config; (void) out;
    return seen.part_answer;
}
esp_err_t esp_lcd_touch_new_spi_stmpe610(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *out)
{
    return esp_lcd_touch_new_spi_xpt2046(io, config, out);
}
esp_err_t spi_bus_add_device(spi_host_device_t host, const spi_device_interface_config_t *config, spi_device_handle_t *out)
{
    (void) host; (void) config; (void) out;
    return ESP_FAIL;
}
esp_err_t spi_bus_remove_device(spi_device_handle_t device) { (void) device; return ESP_OK; }
esp_err_t spi_device_transmit(spi_device_handle_t device, spi_transaction_t *transaction) { (void) device; (void) transaction; return ESP_FAIL; }
esp_err_t gpio_set_level(int gpio, uint32_t level) { (void) gpio; (void) level; return ESP_OK; }
int gpio_get_level(int gpio) { (void) gpio; return 0; }
void esp_rom_delay_us(uint32_t us) { (void) us; }

static esp_err_t open_part(board_io_touch_kind_t kind, const board_io_touch_spi_bus_t *own_bus)
{
    esp_lcd_touch_handle_t touch = NULL;
    const board_io_touch_spi_t config = {.own_bus = own_bus, .chip_select = 38, .x_max = 480, .y_max = 272};
    seen.opened = seen.freed = seen.deleted = 0;
    seen.device_host = seen.chip_select = -1;
    return board_io_touch_open_spi(kind, &config, &touch, NULL);
}

#if SOC_SPI_PERIPH_NUM > 2
static void check_opened(const board_io_touch_spi_bus_t *own)
{
    CHECK(open_part(BOARD_IO_TOUCH_XPT2046, own) == ESP_OK && seen.opened == 1 && seen.freed == 0, "a bus of its own is opened once and stays open");
    CHECK(seen.bus_host == SPI3_HOST && seen.device_host == SPI3_HOST, "it is SPI3_HOST");
    CHECK(seen.pins.sclk_io_num == 12 && seen.pins.mosi_io_num == 11 && seen.pins.miso_io_num == 13, "on the three pins named");
    CHECK(seen.pins.quadwp_io_num == -1 && seen.pins.quadhd_io_num == -1, "and no other");
    CHECK(seen.dma == SPI_DMA_DISABLED, "it takes no DMA channel");
    CHECK(open_part(BOARD_IO_TOUCH_STMPE610, own) == ESP_OK && seen.device_host == SPI3_HOST, "an STMPE610 too");
}

static void check_failures(const board_io_touch_spi_bus_t *own)
{
    seen.bus_answer = ESP_ERR_INVALID_STATE;
    CHECK(open_part(BOARD_IO_TOUCH_XPT2046, own) == ESP_ERR_INVALID_STATE && seen.device_host == -1 && seen.freed == 0,
          "a host in use is an answer, and is not freed under its owner");
    seen.bus_answer = ESP_OK;
    seen.device_answer = ESP_ERR_NO_MEM;
    CHECK(open_part(BOARD_IO_TOUCH_XPT2046, own) == ESP_ERR_NO_MEM && seen.freed == 1 && seen.deleted == 0, "no device: the bus is freed");
    seen.device_answer = ESP_OK;
    seen.part_answer = ESP_FAIL;
    CHECK(open_part(BOARD_IO_TOUCH_XPT2046, own) == ESP_FAIL && seen.freed == 1 && seen.deleted == 1, "no part: device and bus are closed");
    CHECK(open_part(BOARD_IO_TOUCH_XPT2046, NULL) == ESP_FAIL && seen.freed == 0 && seen.deleted == 1, "the display's bus is never freed");
}
#endif

int main(void)
{
    static const board_io_touch_spi_bus_t OWN = {.clock = 12, .data_out = 11, .data_in = 13};
    CHECK(open_part(BOARD_IO_TOUCH_XPT2046, NULL) == ESP_OK && seen.opened == 0 && seen.device_host == SPI2_HOST && seen.chip_select == 38,
          "with no bus of its own the touch is a device on the display's");
#if SOC_SPI_PERIPH_NUM > 2
    check_opened(&OWN);
    check_failures(&OWN);
#else
    CHECK(open_part(BOARD_IO_TOUCH_XPT2046, &OWN) == ESP_ERR_NOT_SUPPORTED && seen.opened == 0 && seen.device_host == -1,
          "a chip with no third SPI host says so and opens nothing");
#endif
    return failures;
}
