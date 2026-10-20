/* @req HW-10 @req HW-69. A MIPI-DSI panel: the PHY's LDO, the DSI bus, a DBI channel for the controller's init
 * sequence and a DPI panel scanning two PSRAM framebuffers. The timing and the link are the board's; a board
 * that states none is refused, never given a default. */
#include "board_io_display.h"

#if SOC_MIPI_DSI_SUPPORTED
#include <string.h>

#include "board_io_sync.h"
#include "driver/ppa.h"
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
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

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

/* What the open in force took, for board_io_dsi_close(). */
static esp_ldo_channel_handle_t s_ldo;
static esp_lcd_dsi_bus_handle_t s_bus;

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
    s_ldo = ldo;
    s_bus = bus;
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

void board_io_dsi_close(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t command_io)
{
    esp_lcd_panel_del(panel);
    esp_lcd_panel_io_del(command_io);
    esp_lcd_del_dsi_bus(s_bus);
    if (s_ldo) {
        esp_ldo_release_channel(s_ldo);
    }
    s_ldo = NULL;
    s_bus = NULL;
}

/* @req HW-93. Who hears that a flushed area is in the framebuffer, and how far the copies turn. */
static board_io_dsi_copied_t s_copied;
static void *s_copied_context;
static int s_turn_degrees;
/* NULL once the PPA refused an area: the CPU copies from then on, as a refusal would recur every flush. */
static ppa_client_handle_t s_turner;
static bool (*s_copy_end)(esp_lcd_panel_handle_t panel);   /* the driver's; it calls copy_done() */
static volatile int s_parts_left;   /* PPA transactions of this copy still running */
/* @req HW-95. Squeezing in strips of 16 logical lines (columns at 0 and 180, rows at 90 and 270): where each starts on
 * the glass's columns, unturned, and its scale. */
static const uint16_t *s_strip_starts;
static const uint8_t *s_strip_sixteenths;
static int s_source_x, s_source_width;   /* the logical lines of the next copy; width 0: no squeeze */
static int s_block_stride, s_block_offset;   /* the next copy's pixels, when LVGL's columns are its lines; stride 0: none */
static bool s_strips_refused;            /* the PPA refused a run once: the CPU squeezes from then on */

/* @req HW-93. The scan-out's frame-to-frame gap, kept by the DMA re-arm interrupt, which runs with the cache off (CONFIG_LCD_DSI_ISR_CACHE_SAFE,
 * display-fleet#2737): a flash write that stalls the re-arm shows as a long gap. */
enum { LATE_FRAME_US = 30000 };   /* one frame is 17.3 ms at 70 MHz */
static volatile int64_t s_frame_last_us;
static volatile uint32_t s_frames, s_frames_late, s_frame_gap_max_us;

static bool IRAM_ATTR frame_done(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *event, void *context)
{
    (void) panel;
    (void) event;
    (void) context;
    int64_t now = esp_timer_get_time();
    if (s_frame_last_us) {
        uint32_t gap = (uint32_t) (now - s_frame_last_us);
        s_frames_late += gap > LATE_FRAME_US;
        if (gap > s_frame_gap_max_us) {
            s_frame_gap_max_us = gap;
        }
    }
    s_frame_last_us = now;
    s_frames++;
    return false;
}

void board_io_dsi_frame_stats(board_io_frame_stats_t *out)
{
    out->frames = s_frames;
    out->late = s_frames_late;
    out->gap_max_us = s_frame_gap_max_us;
    s_frames = s_frames_late = s_frame_gap_max_us = 0;
}

/* The IRAM_ATTR is the driver's demand with CONFIG_LCD_DSI_ISR_CACHE_SAFE: an on_color_trans_done outside IRAM is refused. */
static bool IRAM_ATTR copy_done(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *event, void *context)
{
    (void) panel;
    (void) event;
    (void) context;
    s_copied(s_copied_context);
    return false;
}

static bool turn_done(ppa_client_handle_t client, ppa_event_data_t *event, void *panel)
{
    (void) client;
    (void) event;
    if (__atomic_sub_fetch(&s_parts_left, 1, __ATOMIC_ACQ_REL) > 0) {
        return false;
    }
    return s_copy_end(panel);
}

/* The landed area's pixels from LVGL's compact buffer: a source pixel (column, row) lands turned clockwise. */
static void copy_by_cpu(const esp_lcd_draw_bitmap_hook_data_t *hook, int degrees)
{
    const uint16_t *source = (const uint16_t *) hook->src_data + s_block_offset;
    uint16_t *frame = hook->dst_data;
    int landed_width = hook->dst_x_end - hook->dst_x_start, landed_height = hook->dst_y_end - hook->dst_y_start;
    bool quarter = degrees % 180;
    int width = quarter ? landed_height : landed_width, height = quarter ? landed_width : landed_height;
    int stride = s_block_stride ? s_block_stride : width;
    for (int row = 0; row < height; row++) {
        for (int column = 0; column < width; column++) {
            int x = degrees == 90 ? height - 1 - row : degrees == 180 ? width - 1 - column : degrees == 270 ? row : column;
            int y = degrees == 90 ? column : degrees == 180 ? height - 1 - row : degrees == 270 ? width - 1 - column : row;
            frame[(size_t) (hook->dst_y_start + y) * hook->dst_x_size + hook->dst_x_start + x] =
                source[(size_t) row * stride + column];
        }
    }
    esp_cache_msync(frame + (size_t) hook->dst_y_start * hook->dst_x_size,
                    (size_t) landed_height * hook->dst_x_size * sizeof *frame,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* @req HW-95. Glass column of the strips from `start` to `end`: 90 and 180 land from the frame's far end. */
static int strip_glass_x(const esp_lcd_draw_bitmap_hook_data_t *hook, int start, int end, int degrees)
{
    return degrees == 90 || degrees == 180 ? hook->dst_x_size - end : start;
}

/* @req HW-95. One strip squeezed (nearest line) and turned on the CPU, where the PPA refused. A line is a source column
 * at 0 and 180 and a source row at 90 and 270; the landed rows are the other axis. */
static void strip_by_cpu(const esp_lcd_draw_bitmap_hook_data_t *hook, int strip, int degrees)
{
    const uint16_t *source = hook->src_data;
    uint16_t *frame = hook->dst_data;
    bool quarter = degrees % 180;
    int rows = hook->dst_y_end - hook->dst_y_start;
    int in_x = strip * 16 - s_source_x, in_width = s_source_x + s_source_width - strip * 16;
    in_width = in_width > 16 ? 16 : in_width;
    int start = s_strip_starts[strip], out = s_strip_starts[strip + 1] - start;
    for (int line = 0; line < rows; line++) {
        int frame_row = degrees == 180 || degrees == 270 ? hook->dst_y_end - 1 - line : hook->dst_y_start + line;
        for (int column = 0; column < out; column++) {
            int from = in_x + (2 * column + 1) * in_width / (2 * out);
            int glass_x = degrees == 90 || degrees == 180 ? hook->dst_x_size - 1 - start - column : start + column;
            frame[(size_t) frame_row * hook->dst_x_size + glass_x] =
                quarter ? source[(size_t) from * rows + line] : source[(size_t) line * s_source_width + from];
        }
    }
}

/* The PPA's output: the framebuffer, written from column `x` and the area's first row. */
static ppa_out_pic_blk_config_t framebuffer_block(const esp_lcd_draw_bitmap_hook_data_t *hook, int x)
{
    return (ppa_out_pic_blk_config_t) {.buffer = hook->dst_data,
                                       .buffer_size = (uint32_t) hook->dst_x_size * hook->dst_y_size * hook->bits_per_pixel / 8,
                                       .pic_w = hook->dst_x_size, .pic_h = hook->dst_y_size, .block_offset_x = x,
                                       .block_offset_y = hook->dst_y_start, .srm_cm = PPA_SRM_COLOR_MODE_RGB565};
}

/* The turn the PPA is asked for to land the pixels `degrees` clockwise: it turns counter-clockwise. */
static ppa_srm_rotation_angle_t ppa_angle(int degrees)
{
    static const ppa_srm_rotation_angle_t COUNTER_CLOCKWISE[4] = {
        PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_270, PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_90};
    return COUNTER_CLOCKWISE[degrees / 90 % 4];
}

/* The last strip of the run that starts at `strip`: whole strips at its scale. */
static int run_end(int strip, int last)
{
    int end = strip;
    while (end < last && s_strip_sixteenths[end + 1] == s_strip_sixteenths[strip] &&
           s_source_x + s_source_width - (end + 1) * 16 >= 16) {
        end++;
    }
    return end;
}

/* Said once per refusal; only an invalid argument would recur every flush, anything else costs this run the CPU. */
static bool ppa_refused(const char *what, esp_err_t result)
{
    bool recurs = result == ESP_ERR_INVALID_ARG;
    ESP_LOGW(TAG, "the PPA refused %s (%s): the CPU takes it %s", what, esp_err_to_name(result), recurs ? "from now on" : "this time");
    return recurs;
}

/* The driver's own copy stays where our hooks could not be set. */
static const char *driver_copies(const char *what, esp_err_t result)
{
    ESP_LOGW(TAG, "no %s (%s): draw_bitmap copies as the driver does", what, esp_err_to_name(result));
    return NULL;
}

/* @req HW-95. The PPA's job for strips `strip`..`end` (`in_width` lines of the source): scaled along the source's columns at
 * 0 and 180 and along its rows at 90 and 270, where the landed rows are the source's other axis. */
static ppa_srm_oper_config_t strip_run(esp_lcd_panel_handle_t panel, const esp_lcd_draw_bitmap_hook_data_t *hook, int strip,
                                       int end, int in_width, int degrees)
{
    bool quarter = degrees % 180;
    int rows = hook->dst_y_end - hook->dst_y_start, in_x = strip * 16 - s_source_x;
    float scale = s_strip_sixteenths[strip] / 16.0f;
    return (ppa_srm_oper_config_t) {
        .in = {.buffer = hook->src_data, .pic_w = quarter ? rows : s_source_width, .pic_h = quarter ? s_source_width : rows,
               .block_w = quarter ? rows : in_width, .block_h = quarter ? in_width : rows,
               .block_offset_x = quarter ? 0 : in_x, .block_offset_y = quarter ? in_x : 0,
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = framebuffer_block(hook, strip_glass_x(hook, s_strip_starts[strip], s_strip_starts[end + 1], degrees)),
        .rotation_angle = ppa_angle(degrees),
        .scale_x = quarter ? 1.0f : scale,
        .scale_y = quarter ? scale : 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
        .user_data = panel,
    };
}

/* @req HW-95. The logical area in strips: each run of whole strips at one scale is scaled onto its columns and turned
 * by the PPA in one transaction (scaled along the source's rows at 90 and 270), the copy done when the last reports. A run the PPA refuses, and every later
 * one, goes to the CPU strip by strip. */
static void strips_copy(esp_lcd_panel_handle_t panel, const esp_lcd_draw_bitmap_hook_data_t *hook, int degrees)
{
    int first = s_source_x / 16, last = (s_source_x + s_source_width - 1) / 16;
    int rows = hook->dst_y_end - hook->dst_y_start;
    __atomic_store_n(&s_parts_left, 1, __ATOMIC_RELEASE);   /* held until every run is queued */
    bool cpu_touched = false;
    for (int strip = first; strip <= last;) {
        int in_x = strip * 16 - s_source_x;
        int end = run_end(strip, last);
        int in_width = s_source_x + s_source_width - strip * 16;
        in_width = in_width > (end - strip + 1) * 16 ? (end - strip + 1) * 16 : in_width;
        if (in_x < 0 || in_width <= 0) {
            strip = end + 1;   /* off the strip grid: nothing to copy */
            continue;
        }
        if (s_turner && !s_strips_refused) {
            ppa_srm_oper_config_t squeeze = strip_run(panel, hook, strip, end, in_width, degrees);
            __atomic_add_fetch(&s_parts_left, 1, __ATOMIC_ACQ_REL);
            esp_err_t result = ppa_do_scale_rotate_mirror(s_turner, &squeeze);
            if (result == ESP_OK) {
                strip = end + 1;
                continue;
            }
            __atomic_sub_fetch(&s_parts_left, 1, __ATOMIC_ACQ_REL);
            s_strips_refused = ppa_refused("strips", result) || s_strips_refused;
        }
        for (; strip <= end; strip++) {
            strip_by_cpu(hook, strip, degrees);
        }
        cpu_touched = true;
    }
    if (cpu_touched) {
        uint16_t *frame = hook->dst_data;
        esp_cache_msync(frame + (size_t) hook->dst_y_start * hook->dst_x_size, (size_t) rows * hook->dst_x_size * 2,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    if (__atomic_sub_fetch(&s_parts_left, 1, __ATOMIC_ACQ_REL) == 0) {   /* the held one: every run is done */
        hook->on_hook_end(panel);
    }
}

/* draw_bitmap derives the source's shape from the landed area, which a quarter turn transposes: undone here. */
static esp_err_t copy_hook(esp_lcd_panel_handle_t panel, const esp_lcd_draw_bitmap_hook_data_t *hook, void *context)
{
    (void) context;
    int degrees = s_turn_degrees;
    s_copy_end = hook->on_hook_end;
    if (s_strip_starts && s_source_width) {   /* @req HW-95 */
        strips_copy(panel, hook, degrees);
        return ESP_OK;
    }
    __atomic_store_n(&s_parts_left, 1, __ATOMIC_RELEASE);
    if (s_turner) {
        bool quarter = degrees % 180;
        uint32_t landed_width = hook->dst_x_end - hook->dst_x_start, landed_height = hook->dst_y_end - hook->dst_y_start;
        uint32_t width = quarter ? landed_height : landed_width, height = quarter ? landed_width : landed_height;
        ppa_srm_oper_config_t copy = {
            .in = {.buffer = hook->src_data, .pic_w = s_block_stride ? (uint32_t) s_block_stride : width, .pic_h = height,
                   .block_w = width, .block_h = height, .block_offset_x = (uint32_t) s_block_offset,
                   .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
            .out = framebuffer_block(hook, hook->dst_x_start),
            .rotation_angle = ppa_angle(degrees),
            .scale_x = 1.0f,
            .scale_y = 1.0f,
            .mode = PPA_TRANS_MODE_NON_BLOCKING,
            .user_data = panel,
        };
        esp_err_t result = ppa_do_scale_rotate_mirror(s_turner, &copy);
        if (result == ESP_OK) {
            return ESP_OK;
        }
        if (ppa_refused("an area", result)) {
            ppa_unregister_client(s_turner);
            s_turner = NULL;
        }
    }
    copy_by_cpu(hook, degrees);
    hook->on_hook_end(panel);
    return ESP_OK;
}

const char *board_io_dsi_copy_start(esp_lcd_panel_handle_t panel, board_io_dsi_copied_t copied, void *context, bool allow_ppa)
{
    s_copied = copied;
    s_copied_context = context;
    esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_color_trans_done = copy_done, .on_frame_buf_complete = frame_done};
    esp_err_t registered = esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL);
    if (registered != ESP_OK) {
        return driver_copies("copy callback", registered);
    }
    ppa_client_config_t client = {.oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 2};
    esp_err_t result = ESP_OK;
    if (!allow_ppa) {   /* dsicopy=cpu: s_turner stays NULL */
        ESP_LOGW(TAG, "dsicopy=cpu: no PPA client, the CPU copies each flush");
    } else {
        result = ppa_register_client(&client, &s_turner);
        if (result == ESP_OK) {
            ppa_event_callbacks_t events = {.on_trans_done = turn_done};
            result = ppa_client_register_event_callbacks(s_turner, &events);
        }
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "no PPA (%s): the CPU copies each flush", esp_err_to_name(result));
            if (s_turner) {
                ppa_unregister_client(s_turner);
                s_turner = NULL;
            }
        }
    }
    esp_lcd_panel_hooks_t hooks = {.draw_bitmap_hook = copy_hook};
    registered = esp_lcd_dpi_panel_register_hooks(panel, &hooks, NULL);
    if (registered != ESP_OK) {   /* the callback would fire for the driver's own copy: take it back */
        esp_lcd_dpi_panel_event_callbacks_t none = {0};
        esp_lcd_dpi_panel_register_event_callbacks(panel, &none, NULL);
        return driver_copies("copy hook", registered);
    }
    return s_turner ? "ppa" : "cpu";
}

esp_err_t board_io_dsi_copy_turn(int degrees)
{
    if (degrees != 0 && degrees != 90 && degrees != 180 && degrees != 270) {
        return ESP_ERR_INVALID_ARG;
    }
    s_turn_degrees = degrees;
    return ESP_OK;
}

bool board_io_dsi_copy_strips(const uint16_t *starts, const uint8_t *sixteenths, int strips)
{
    if (!s_turner || !starts || !sixteenths || strips <= 0) {
        return false;   /* without the PPA the CPU's own squeeze stays */
    }
    /* One transaction a run of strips at one scale, all queued before the first ends. */
    int runs = 1;
    for (int strip = 1; strip < strips; strip++) {
        runs += sixteenths[strip] != sixteenths[strip - 1];
    }
    ppa_client_handle_t wider = NULL;
    ppa_client_config_t client = {.oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = (uint32_t) runs + 1};
    ppa_event_callbacks_t events = {.on_trans_done = turn_done};
    if (ppa_register_client(&client, &wider) != ESP_OK || ppa_client_register_event_callbacks(wider, &events) != ESP_OK) {
        ESP_LOGW(TAG, "no PPA client for %d runs of strips: the CPU squeezes", runs);
        if (wider) {
            ppa_unregister_client(wider);
        }
        return false;
    }
    ppa_unregister_client(s_turner);
    s_turner = wider;
    s_strip_starts = starts;
    s_strip_sixteenths = sixteenths;
    return true;
}

void board_io_dsi_copy_source(int logical_x, int logical_width)
{
    s_source_x = logical_x;
    s_source_width = logical_width;
}

void board_io_dsi_copy_block(int stride, int offset)
{
    s_block_stride = stride;
    s_block_offset = offset;
}
#endif
