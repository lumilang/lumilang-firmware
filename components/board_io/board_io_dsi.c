/* @req HW-10. A MIPI-DSI panel: the PHY's LDO, the DSI bus, a DBI channel for the controller's init
 * sequence and a DPI panel scanning two PSRAM framebuffers. */
#include "board_io_display.h"
#include "board_io_sync.h"

#if SOC_MIPI_DSI_SUPPORTED
#include <string.h>

#include "esp_cache.h"
#include "esp_check.h"
#include "esp_lcd_ek79007.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"

static const char *TAG = "disp";

/* boards/waveshare-p4-7b.yml's init_override: the driver's gamma (tuned for the EV board)
 * lifts this panel's shadows; 0x88 is its flat curve, then sleep-out with 120 ms. */
static const ek79007_lcd_init_cmd_t WAVESHARE_P4_7B_INIT[] = {
    {0x80, (uint8_t[]){0x88}, 1, 0}, {0x81, (uint8_t[]){0x88}, 1, 0},
    {0x82, (uint8_t[]){0x88}, 1, 0}, {0x83, (uint8_t[]){0x88}, 1, 0},
    {0x84, (uint8_t[]){0x88}, 1, 0}, {0x85, (uint8_t[]){0x88}, 1, 0},
    {0x86, (uint8_t[]){0x88}, 1, 0}, {0x11, (uint8_t[]){0x00}, 0, 120},
};

esp_err_t board_io_dsi_open(const board_io_dsi_t *config, esp_lcd_panel_handle_t *panel)
{
    if (config->ldo_channel > 0) {
        esp_ldo_channel_handle_t ldo = NULL;
        esp_ldo_channel_config_t ldo_config = {.chan_id = config->ldo_channel, .voltage_mv = config->ldo_millivolts};
        ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_config, &ldo), TAG, "the DSI PHY's LDO");
    }
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = (uint8_t) config->lanes,
        .phy_clk_src = 0,                       /* the driver's per-revision default */
        .lane_bit_rate_mbps = (float) config->lane_mbps,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &bus), TAG, "the DSI bus");
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), TAG, "the DBI channel");
    esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = 0,
        .dpi_clock_freq_mhz = (float) config->pclk_hz / 1e6f,
        .in_color_format = ESP_COLOR_FOURCC_RGB16,
        .out_color_format = ESP_COLOR_FOURCC_RGB16,
        .num_fbs = 2,
        .video_timing = {
            .h_size = (uint32_t) config->width,
            .v_size = (uint32_t) config->height,
            BOARD_IO_SYNC_FIELDS(config->sync),
        },
    };
    bool waveshare_7b = config->board && !strcmp(config->board, "waveshare-p4-7b");
    ek79007_vendor_config_t vendor = {
        .init_cmds = waveshare_7b ? WAVESHARE_P4_7B_INIT : NULL,
        .init_cmds_size = waveshare_7b ? sizeof WAVESHARE_P4_7B_INIT / sizeof WAVESHARE_P4_7B_INIT[0] : 0,
        .mipi_config = {.dsi_bus = bus, .dpi_config = &dpi, .lane_num = (uint8_t) config->lanes},
    };
    esp_lcd_panel_dev_config_t device = {
        .reset_gpio_num = config->reset_gpio,
        .rgb_ele_order = config->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    if (board_io_panel_kind(config->controller) != BOARD_IO_PANEL_EK79007) {
        ESP_LOGE(TAG, "no DSI driver for controller %s", config->controller);
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_ek79007(io, &device, panel), TAG, "the EK79007");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(*panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(*panel), TAG, "panel init");
    /* DPI scans from here on: both framebuffers are uninitialised PSRAM until cleared and
     * written back. Partial flushes then land in the one on show. */
    void *framebuffers[2] = {NULL, NULL};
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(*panel, 2, &framebuffers[0], &framebuffers[1]), TAG,
                        "framebuffers");
    size_t frame_bytes = (size_t) config->width * config->height * 2;
    for (int frame = 0; frame < 2; frame++) {
        memset(framebuffers[frame], 0, frame_bytes);
        esp_cache_msync(framebuffers[frame], frame_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    ESP_LOGI(TAG, "dsi panel scanning: %dx%d, %d lanes at %d Mbps, dpi %d Hz", config->width,
             config->height, config->lanes, config->lane_mbps, config->pclk_hz);
    return ESP_OK;
}
#endif
