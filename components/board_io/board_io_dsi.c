/* @req HW-10 @req HW-69. A MIPI-DSI panel: the PHY's LDO, the DSI bus, a DBI channel for the controller's init
 * sequence and a DPI panel scanning two PSRAM framebuffers. The timing and the link are the board's; a board
 * that states none is refused, never given a default. */
#include "board_io_display.h"

#if SOC_MIPI_DSI_SUPPORTED
#include <string.h>

#include "board_io_sync.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_lcd_ek79007.h"
#include "esp_lcd_ili9881c.h"
#include "esp_lcd_jd9165.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_st7121.h"
#include "esp_lcd_st7123.h"
#include "esp_lcd_st7701.h"
#include "esp_lcd_st7703.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"

static const char *TAG = "disp";

/* board_io_lcd_command_t is cast to each driver's init type; they must stay one layout. */
#define SAME_LAYOUT(type)                                                                                 \
    _Static_assert(sizeof(type) == sizeof(board_io_lcd_command_t)                                         \
                       && offsetof(type, cmd) == offsetof(board_io_lcd_command_t, command)               \
                       && offsetof(type, data) == offsetof(board_io_lcd_command_t, data)                 \
                       && offsetof(type, data_bytes) == offsetof(board_io_lcd_command_t, length)         \
                       && offsetof(type, delay_ms) == offsetof(board_io_lcd_command_t, delay_ms),        \
                   #type " is not board_io_lcd_command_t's layout")
SAME_LAYOUT(ek79007_lcd_init_cmd_t);
SAME_LAYOUT(jd9365_lcd_init_cmd_t);
SAME_LAYOUT(jd9165_lcd_init_cmd_t);
SAME_LAYOUT(ili9881c_lcd_init_cmd_t);
SAME_LAYOUT(st7703_lcd_init_cmd_t);
SAME_LAYOUT(st7123_lcd_init_cmd_t);
SAME_LAYOUT(st7121_lcd_init_cmd_t);
SAME_LAYOUT(st7701_lcd_init_cmd_t);

/* The vendor config every DSI driver takes: an init override (NULL: the driver's own), the bus and the DPI
 * timing; `lane_num` is set after, where the driver has one. */
#define DSI_VENDOR(type, override, bus, dpi)                                                    \
    (type) {                                                                                    \
        .init_cmds = (override) ? (const void *) (override)->commands : NULL,                   \
        .init_cmds_size = (override) ? (uint16_t) (override)->count : 0,                        \
        .mipi_config = {.dsi_bus = (bus), .dpi_config = (dpi)},                                 \
    }

static esp_err_t create(board_io_panel_kind_t kind, const board_io_dsi_t *config, esp_lcd_panel_io_handle_t io,
                        esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dpi_panel_config_t *dpi,
                        esp_lcd_panel_dev_config_t *device, esp_lcd_panel_handle_t *panel)
{
    const board_io_init_override_t *override = board_io_init_override(config->board, kind);
    switch (kind) {
    case BOARD_IO_PANEL_EK79007: {
        ek79007_vendor_config_t vendor = DSI_VENDOR(ek79007_vendor_config_t, override, bus, dpi);
        vendor.mipi_config.lane_num = (uint8_t) config->lanes;
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_ek79007(io, device, panel);
    }
    case BOARD_IO_PANEL_JD9365: {
        jd9365_vendor_config_t vendor = DSI_VENDOR(jd9365_vendor_config_t, override, bus, dpi);
        vendor.mipi_config.lane_num = (uint8_t) config->lanes;
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_jd9365(io, device, panel);
    }
    case BOARD_IO_PANEL_ILI9881C: {
        ili9881c_vendor_config_t vendor = DSI_VENDOR(ili9881c_vendor_config_t, override, bus, dpi);
        vendor.mipi_config.lane_num = (uint8_t) config->lanes;
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_ili9881c(io, device, panel);
    }
    case BOARD_IO_PANEL_JD9165: {
        jd9165_vendor_config_t vendor = DSI_VENDOR(jd9165_vendor_config_t, override, bus, dpi);
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_jd9165(io, device, panel);
    }
    case BOARD_IO_PANEL_ST7703: {
        st7703_vendor_config_t vendor = DSI_VENDOR(st7703_vendor_config_t, override, bus, dpi);
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_st7703(io, device, panel);
    }
    case BOARD_IO_PANEL_ST7123: {
        st7123_vendor_config_t vendor = DSI_VENDOR(st7123_vendor_config_t, override, bus, dpi);
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_st7123(io, device, panel);
    }
    case BOARD_IO_PANEL_ST7121: {
        st7121_vendor_config_t vendor = DSI_VENDOR(st7121_vendor_config_t, override, bus, dpi);
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_st7121(io, device, panel);
    }
    case BOARD_IO_PANEL_ST7701: {
        st7701_vendor_config_t vendor = DSI_VENDOR(st7701_vendor_config_t, override, bus, dpi);
        vendor.flags.use_mipi_interface = 1;
        device->vendor_config = &vendor;
        return esp_lcd_new_panel_st7701(io, device, panel);
    }
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
}

esp_err_t board_io_dsi_open(const board_io_dsi_t *config, esp_lcd_panel_handle_t *panel,
                            esp_lcd_panel_io_handle_t *command_io)
{
    board_io_panel_kind_t kind = board_io_panel_kind(config->controller);
    if (!board_io_dsi_controller(kind)) {
        ESP_LOGE(TAG, "no DSI driver for controller %s", config->controller);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (config->pclk_hz <= 0 || config->lanes <= 0 || config->lane_mbps <= 0) {
        ESP_LOGE(TAG, "the %s board states no DSI timing or link (pclk %d Hz, %d lanes at %d Mbps) - refused, "
                      "never given a default", config->controller, config->pclk_hz, config->lanes, config->lane_mbps);
        return ESP_ERR_INVALID_ARG;
    }
    /* Each step's failure releases what the steps before it took, so a refused board leaves nothing held. */
    esp_ldo_channel_handle_t ldo = NULL;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    *panel = NULL;
    esp_err_t ret = ESP_OK;   /* ESP_GOTO_ON_ERROR writes ret */
    if (config->ldo_channel > 0) {
        esp_ldo_channel_config_t ldo_config = {.chan_id = config->ldo_channel, .voltage_mv = config->ldo_millivolts};
        ESP_GOTO_ON_ERROR(esp_ldo_acquire_channel(&ldo_config, &ldo), fail, TAG, "the DSI PHY's LDO");
    }
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = (uint8_t) config->lanes,
        .phy_clk_src = 0,                       /* the driver's per-revision default */
        .lane_bit_rate_mbps = (float) config->lane_mbps,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &bus), fail, TAG, "the DSI bus");
    esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), fail, TAG, "the DBI channel");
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
    esp_lcd_panel_dev_config_t device = {
        .reset_gpio_num = config->reset_gpio,
        .rgb_ele_order = config->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_GOTO_ON_ERROR(create(kind, config, io, bus, &dpi, &device, panel), fail, TAG, "the %s", config->controller);
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(*panel), fail, TAG, "panel reset");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(*panel), fail, TAG, "panel init");
    /* DPI scans from here on: both framebuffers are uninitialised PSRAM until cleared and
     * written back. Partial flushes then land in the one on show. */
    void *framebuffers[2] = {NULL, NULL};
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(*panel, 2, &framebuffers[0], &framebuffers[1]), fail, TAG,
                      "framebuffers");
    size_t frame_bytes = (size_t) config->width * config->height * 2;
    for (int frame = 0; frame < 2; frame++) {
        memset(framebuffers[frame], 0, frame_bytes);
        esp_cache_msync(framebuffers[frame], frame_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    ESP_LOGI(TAG, "dsi panel scanning: %dx%d, %d lanes at %d Mbps, dpi %d Hz", config->width,
             config->height, config->lanes, config->lane_mbps, config->pclk_hz);
    *command_io = io;
    return ESP_OK;

fail:
    if (*panel) {
        esp_lcd_panel_del(*panel);
        *panel = NULL;
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    if (bus) {
        esp_lcd_del_dsi_bus(bus);
    }
    if (ldo) {
        esp_ldo_release_channel(ldo);
    }
    return ret;
}
#endif
