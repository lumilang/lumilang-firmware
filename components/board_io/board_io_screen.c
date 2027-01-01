/* @req HW-152 @req HW-97 @req HW-68 @req HW-65 @req HW-23. The panel's bring-up of an SPI, i80, QSPI or e-paper display, logged under the display's tag. */
#include <string.h>

#include "sdkconfig.h"

#include "board_io_display.h"
#include "board_io_flush_cost.h"
#include "board_io_init_driver.h"
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
#include "epd_colour.h"
#endif
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "disp";

/* The board yml's 80 MHz is the i80 peripheral source clock, not BOARD_IO_I80_PCLK_HZ. */
#define QUEUE_DEPTH 10
#define EPD_TRANSFER_BYTES 4096   /* @req HW-23. epd_panel.c sends in 1 KB pieces. */

bool board_io_screen_is_epd(const char *controller, board_io_screen_bus_t bus)
{
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    if (bus == BOARD_IO_SCREEN_SPI && epd_colour_named(controller)) {   /* @req HW-251 */
        return true;
    }
#endif
    return bus == BOARD_IO_SCREEN_SPI && (strstr(controller, "SSD1683") || strstr(controller, "UC8179")
                                          || (BOARD_IO_WITH_SSD1677 && board_io_panel_kind(controller) == BOARD_IO_PANEL_SSD1677)
                                          || (BOARD_IO_WITH_JD79676 && board_io_panel_kind(controller) == BOARD_IO_PANEL_JD79676)
                                          || (BOARD_IO_WITH_IT8951 && board_io_panel_kind(controller) == BOARD_IO_PANEL_IT8951));
}

/* A colour e-paper runs at its vendor's clock (HW-251). */
static int spi_clock_hz(const board_io_screen_config_t *config, bool epd)
{
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    if (epd) {
        return epd_colour_clock_hz(config->board, config->controller, BOARD_IO_EPD_PCLK_HZ);
    }
#else
    (void) config;
#endif
    return epd ? BOARD_IO_EPD_PCLK_HZ : BOARD_IO_SPI_PCLK_HZ;
}

/* @req HW-65. A controller with no driver here is refused, said, before its bus opens; one the corpus has always sent the ILI9341
 * init keeps it, and says so. */
static esp_err_t choose_driver(const board_io_screen_config_t *config, board_io_panel_kind_t *kind, const board_io_panel_driver_t *sent)
{
    if (sent) {   /* @req HW-288: the setup's own table stands before any init here */
        *kind = BOARD_IO_PANEL_UNKNOWN;
        return ESP_OK;
    }
    board_io_lcd_choice_t choice = board_io_lcd_choose(config->controller, kind);   /* @req HW-97 */
    if (choice == BOARD_IO_LCD_REFUSED) {
        ESP_LOGE(TAG, "no driver here for controller \"%s\" - refused rather than sent another "
                      "controller's init; a setup line naming a supported one replaces it", config->controller);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (config->bus == BOARD_IO_SCREEN_QSPI && choice != BOARD_IO_LCD_OWN) {   /* @req HW-68: no SPI init speaks QSPI */
        ESP_LOGE(TAG, "no QSPI driver here for controller \"%s\" - refused", config->controller);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (choice == BOARD_IO_LCD_FALLTHROUGH) {
        ESP_LOGW(TAG, "controller \"%s\" has no driver of its own here: driven with the ILI9341 init, as before", config->controller);
    }
    return ESP_OK;
}

static esp_err_t open_bus(const board_io_screen_config_t *config, board_io_panel_kind_t kind, bool epd, esp_lcd_panel_io_handle_t *io)
{
    const int *signals = config->signals;
    if (config->bus == BOARD_IO_SCREEN_I80) {
#if !SOC_LCD_I80_SUPPORTED
        ESP_LOGE(TAG, "this configuration is an i80 panel and this chip has no i80 lcd peripheral to drive one with");
        return ESP_ERR_NOT_SUPPORTED;
#else
        board_io_i80_bus_t bus = {.wr = signals[0], .dc = signals[2], .data = config->data, .data_width = config->data_width,
                                  .max_transfer = config->max_transfer};
        esp_lcd_i80_bus_handle_t handle = NULL;
        esp_err_t error = board_io_i80_bus_open(&bus, &handle);
        if (error != ESP_OK) {
            return error;
        }
        /* The RD line is not part of esp_lcd's model of an i80 bus, and a panel whose RD floats will not answer. */
        if (signals[1] >= 0) {
            gpio_config_t read_line = {.pin_bit_mask = 1ULL << signals[1], .mode = GPIO_MODE_OUTPUT};
            gpio_config(&read_line);
            gpio_set_level(signals[1], 1);
        }
        board_io_i80_io_t io_config = {.cs = signals[3], .pclk_hz = board_io_init_clock_hz(config->controller, BOARD_IO_I80_PCLK_HZ), .queue_depth = QUEUE_DEPTH};
        return board_io_i80_io_open(handle, &io_config, io);
#endif
    }
    if (config->bus == BOARD_IO_SCREEN_QSPI) {   /* @req HW-68 */
        board_io_qspi_bus_t bus = {.sclk = signals[0], .data = {signals[1], signals[2], signals[3], signals[4]},
                                   .max_transfer = config->max_transfer};
        esp_err_t error = board_io_qspi_bus_open(&bus);
        if (error != ESP_OK) {
            return error;
        }
        board_io_qspi_io_t io_config = {.cs = signals[5], .pclk_hz = board_io_init_clock_hz(config->controller, BOARD_IO_QSPI_PCLK_HZ), .spi_mode = board_io_qspi_mode(kind),
                                        .queue_depth = QUEUE_DEPTH};
        board_io_init_identify(config->controller, &io_config, signals[6]);   /* @req HW-288 */
        return board_io_qspi_io_open(&io_config, io);
    }
    board_io_spi_bus_t bus = {
        .sclk = signals[0],
        .mosi = signals[1],
        .miso = signals[2] >= 0 ? signals[2] : config->miso_fallback,   /* @req HW-40: an XPT2046's DOUT */
        .max_transfer = epd ? EPD_TRANSFER_BYTES : config->max_transfer,
    };
    esp_err_t error = board_io_spi_bus_open(&bus);
    if (error != ESP_OK) {
        return error;
    }
    board_io_spi_io_t io_config = {
        .cs = signals[3],
        .dc = signals[4],
        .pclk_hz = board_io_init_clock_hz(config->controller, spi_clock_hz(config, epd)),
        .queue_depth = QUEUE_DEPTH,
#if BOARD_IO_WITH_SSD1677
        .read_back = board_io_spi_io_reads_back(kind, config->controller),
#endif
#if BOARD_IO_WITH_IT8951
        .command_bits = board_io_spi_command_bits(kind),
#endif
    };
    return board_io_spi_io_open(&io_config, io);
}

/* @req HW-288: the row the setup's own table brought (`sent`), else the one for `kind`. */
static const board_io_panel_driver_t *driver_of(board_io_panel_kind_t kind, const board_io_panel_driver_t *sent)
{
    return sent ? sent : board_io_panel_driver(kind);
}

static esp_err_t open_screen(const board_io_screen_config_t *config, board_io_screen_t *screen, const board_io_panel_driver_t *sent)
{
    *screen = (board_io_screen_t) {.epd = board_io_screen_is_epd(config->controller, config->bus)};
    esp_err_t error = choose_driver(config, &screen->kind, sent);
    error = error ? error : open_bus(config, screen->kind, screen->epd, &screen->io);
    if (error) {
        return error;
    }
    const board_io_screen_bus_t bus = config->bus;
    board_io_panel_args_t args = {
        .io = screen->io,
        .reset_gpio = config->signals[bus == BOARD_IO_SCREEN_SPI ? 5 : bus == BOARD_IO_SCREEN_QSPI ? 6 : 4],
        .quad = bus == BOARD_IO_SCREEN_QSPI,
        .bgr = config->bgr,
        .buffer_pixels = config->buffer_pixels,
        .busy_gpio = screen->epd ? config->busy_gpio : -1,
        .width = config->width,
        .height = config->height,
        .colour = config->colour,
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
        .board = config->board,
        .controller = config->controller,
        .cs_gpio = bus == BOARD_IO_SCREEN_SPI ? config->signals[3] : -1,
        .dc_gpio = bus == BOARD_IO_SCREEN_SPI ? config->signals[4] : -1,
        .pclk_hz = bus == BOARD_IO_SCREEN_SPI ? spi_clock_hz(config, screen->epd) : 0,
#endif
#if BOARD_IO_WITH_SSD1677
        .ssd1677_part = board_io_ssd1677_part(config->controller),
#endif
    };
    error = driver_of(screen->kind, sent)->create(&args, &screen->panel);
    if (error) {
        return error;
    }
    const bool restate = !screen->epd && screen->kind == BOARD_IO_PANEL_ST7735;   /* @req HW-65: its init resets MADCTL, BGR too */
    const bool inverted_init = screen->kind == BOARD_IO_PANEL_GC9107;   /* @req HW-170: its table sends INVON */
    const board_io_screen_start_t start = {.gap_x = config->gap_x, .gap_y = config->gap_y,
                                           .set_invert = config->invert || restate || inverted_init, .invert = config->invert,
                                           .set_mirror = restate};   /* the rotation's starting state: mirror off */
    return board_io_screen_start(screen->panel, &start);
}

/* @req HW-288: what a stored table brings on is refused, never an abort that restarts into the same table. */
esp_err_t board_io_screen_open(const board_io_screen_config_t *config, board_io_screen_t *screen)
{
    const board_io_panel_driver_t *sent = board_io_init_driver(config->controller);
    esp_err_t error = open_screen(config, screen, sent);
    return error && sent ? ESP_ERR_NOT_SUPPORTED : error;
}
