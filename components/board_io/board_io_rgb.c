/* @req HW-31. An RGB panel: the host restates every frame, so the timing is the driver; an ST7701 gets its 3-wire
 * init first. Logged under the display's tag, so a boot log reads as it did before this was shared. */
#include "board_io_display.h"
#include "board_io_sync.h"

#if SOC_LCD_RGB_SUPPORTED
#include "board_io_st7701.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"

static const char *TAG = "disp";

/* @req HW-31. Only flags a restart the driver does later in this same VSYNC interrupt;
 * that ISR is not IRAM-safe, so it never runs while the cache is off. */
static IRAM_ATTR bool rgb_restart_on_vsync(esp_lcd_panel_handle_t panel,
                                           const esp_lcd_rgb_panel_event_data_t *event, void *context)
{
    (void) event;
    (void) context;
    esp_lcd_rgb_panel_restart(panel);
    return false;
}

bool board_io_rgb_memory(const board_io_rgb_t *config, size_t *needed, size_t *available)
{
    *needed = (size_t) config->width * config->height * 2;
    *available = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    return *available >= *needed;
}

esp_err_t board_io_rgb_panel_new(const board_io_rgb_t *config, esp_lcd_panel_handle_t *panel)
{
    esp_lcd_rgb_panel_config_t rgb = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = (uint32_t) config->pclk_hz,
            .h_res = (uint32_t) config->width,
            .v_res = (uint32_t) config->height,
            BOARD_IO_SYNC_FIELDS(config->sync),
            .flags = {
                .hsync_idle_low = config->hsync_idle_low,
                .vsync_idle_low = config->vsync_idle_low,
                .de_idle_high = config->de_idle_high,
                .pclk_active_neg = config->pclk_neg,
            },
        },
        .data_width = 16,
        /* ESP-IDF 6.0 replaced bits_per_pixel with a color format; RGB565 is still what this bus carries. */
        .in_color_format = ESP_COLOR_FOURCC_RGB16,
        .out_color_format = ESP_COLOR_FOURCC_RGB16,
        /* Two buffers: an application animates, and tearing is what the second is for. 800x480 costs 1.5 MB of the
         * 8 MB part. A caller that draws a picture in strips takes one, or the strips would alternate between two. */
        .num_fbs = config->single_buffer ? 1 : 2,
        .hsync_gpio_num = config->hsync,
        .vsync_gpio_num = config->vsync,
        .de_gpio_num = config->de,
        .pclk_gpio_num = config->pclk,
        .disp_gpio_num = -1,
        .flags = {.fb_in_psram = 1},
        .bounce_buffer_size_px = (size_t) config->width * (size_t) config->bounce_lines,
    };
    for (int pin_index = 0; pin_index < 16; pin_index++) {
        rgb.data_gpio_nums[pin_index] = config->data[pin_index];
    }

    esp_err_t error = esp_lcd_new_rgb_panel(&rgb, panel);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "the rgb peripheral refused these pins or this timing "
                      "(%s)", esp_err_to_name(error));
        *panel = NULL;
        return error;
    }
    if (config->restart_vsync) {
        esp_lcd_rgb_panel_event_callbacks_t callbacks = {.on_vsync = rgb_restart_on_vsync};
        ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(*panel, &callbacks, NULL));
    }
    ESP_LOGI(TAG, "rgb dma: bounce %u px, restart every vsync %s",
             (unsigned) rgb.bounce_buffer_size_px, config->restart_vsync ? "on" : "off");
    error = esp_lcd_panel_reset(*panel);
    if (error == ESP_OK) {
        error = esp_lcd_panel_init(*panel);
    }
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "the rgb panel would not start refreshing (%s)", esp_err_to_name(error));
        esp_lcd_panel_del(*panel);
        *panel = NULL;
        return error;
    }
    ESP_LOGI(TAG, "rgb panel scanning: %dx%d at %d Hz, de %d vsync %d hsync %d "
                  "pclk %d", config->width, config->height, config->pclk_hz,
             config->de, config->vsync, config->hsync, config->pclk);
    return ESP_OK;
}

esp_err_t board_io_rgb_open(const board_io_rgb_t *config, esp_lcd_panel_handle_t *panel)
{
    size_t frame, psram;
    if (!board_io_rgb_memory(config, &frame, &psram)) {
        ESP_LOGE(TAG, "a %dx%d frame buffer at 16 bpp needs %u B, and this "
                      "board has only %u B of usable PSRAM", config->width, config->height,
                 (unsigned) frame, (unsigned) psram);
        return ESP_ERR_NO_MEM;
    }
    board_io_rgb_init_t init_kind = board_io_rgb_init(config->controller);
    if (init_kind == BOARD_IO_RGB_INIT_BUS && config->init_port) {   /* @req HW-89 */
        const int count = board_io_st7701_send_init(config->init_port, config->board, config->bgr);
        (void) count;   /* read only by ESP_LOGI, which a host build drops */
        ESP_LOGI(TAG, "st7701 init sent: %d ops through the io expander", count);
    } else if (init_kind == BOARD_IO_RGB_INIT_BUS) {
        esp_err_t init = board_io_st7701_init(config->init_spi, config->board, config->bgr);
        if (init != ESP_OK) {
            return init;
        }
    }
    return board_io_rgb_panel_new(config, panel);
}
#endif
