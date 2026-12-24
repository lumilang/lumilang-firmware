/* @req HW-10 @req HW-69. A MIPI-DSI panel: the PHY's LDO, the DSI bus, a DBI channel for the controller's init
 * sequence and a DPI panel scanning two PSRAM framebuffers. The timing and the link are the board's; a board
 * that states none is refused, never given a default. */
#include "board_io_display.h"

#if SOC_MIPI_DSI_SUPPORTED
#include <stdlib.h>
#include <string.h>

#include "board_io_frame_gate.h"
#include "board_io_orient.h"
#include "board_io_ppa_recovery.h"
#include "board_io_sync.h"
#include "driver/ppa.h"
#include "ppa_priv.h"   /* WORKAROUND(esp-idf#19096): ppa_reset() reaches the stuck job and the engine's busy flag; see CMakeLists.txt */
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
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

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

static esp_err_t create(board_io_panel_kind_t kind, const board_io_dsi_t *config, const board_io_init_override_t *override,
                        esp_lcd_panel_io_handle_t io, esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dpi_panel_config_t *dpi,
                        esp_lcd_panel_dev_config_t *device, esp_lcd_panel_handle_t *panel)
{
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
        vendor.init_in_command_mode = override != NULL;   /* a vendor table is sent before DPI scans, as its vendor sends it */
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
static const char *s_driven;

const char *board_io_dsi_driven_controller(void)
{
    return s_driven;
}

/* What board_io_dsi_open() drives: the setup line's controller, or the glass that read back its ID. */
typedef struct {
    const char                     *controller;
    board_io_panel_kind_t           kind;
    const board_io_init_override_t *override;
    int                             pclk_hz;
    board_io_sync_t                 sync;
#if CONFIG_BOARD_IO_DSI_PANEL_ID
    board_io_init_override_t        identified_init;
    board_io_lcd_command_t         *glass_steps;   /* the identified glass's init, unpacked until it is sent */
#endif
} driven_t;

#if CONFIG_BOARD_IO_DSI_PANEL_ID
/* @req HW-90. A board whose glass ships with one of several controllers drives the one that reads back its ID. */
static esp_err_t identify_glass(const board_io_dsi_t *config, const esp_lcd_dsi_bus_config_t *bus_config,
                                const esp_lcd_dbi_io_config_t *dbi, esp_lcd_dsi_bus_handle_t *bus,
                                esp_lcd_panel_io_handle_t *io, driven_t *driven)
{
    const board_io_panel_ids_t *ids = board_io_panel_ids(config->board);
    if (!ids) {
        return ESP_OK;
    }
    bool bus_failed = false;
    const board_io_panel_id_t *found = board_io_dsi_identify(ids, config->reset_gpio, &bus_failed);
    if (bus_failed) {   /* the command engine's state is unknown: a fresh bus and channel */
        esp_lcd_panel_io_del(*io);
        *io = NULL;
        esp_lcd_del_dsi_bus(*bus);
        *bus = NULL;
        ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(bus_config, bus), TAG, "the DSI bus");
        ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(*bus, dbi, io), TAG, "the DBI channel");
    }
    if (found) {
        ESP_LOGI(TAG, "%s: the glass reads back the %s's ID", config->board, found->controller);
    } else {
        found = board_io_panel_id_named(ids, config->controller);
        ESP_LOGE(TAG, "%s: %s - driving the line's %s", config->board,
                 bus_failed ? "the DSI channel failed during the ID read" : "the glass answered none of its IDs",
                 config->controller);
    }
    if (!found) {
        return ESP_OK;
    }
    driven->controller = found->controller;
    driven->kind = board_io_panel_kind(found->controller);
    driven->glass_steps = malloc(sizeof *driven->glass_steps * (size_t) (found->write_count + found->init_count));
    ESP_RETURN_ON_FALSE(driven->glass_steps, ESP_ERR_NO_MEM, TAG, "the %s's init", found->controller);
    driven->identified_init = (board_io_init_override_t) {config->board, driven->kind, driven->glass_steps,
                                                          board_io_panel_id_steps(found, driven->glass_steps)};
    driven->override = &driven->identified_init;
    if (found->pclk_hz > 0) {
        driven->pclk_hz = found->pclk_hz;
        driven->sync = (board_io_sync_t) {found->hsync_pulse, found->hsync_back, found->hsync_front,
                                          found->vsync_pulse, found->vsync_back, found->vsync_front};
    }
    return ESP_OK;
}
#endif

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
    driven_t driven = {.controller = config->controller, .kind = kind, .override = board_io_init_override(config->board, kind),
                       .pclk_hz = config->pclk_hz, .sync = config->sync};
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
#if CONFIG_BOARD_IO_DSI_PANEL_ID
    ESP_GOTO_ON_ERROR(identify_glass(config, &bus_config, &dbi, &bus, &io, &driven), fail, TAG, "the glass's ID");
#endif
    esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = 0,
        .dpi_clock_freq_mhz = (float) driven.pclk_hz / 1e6f,
        .in_color_format = ESP_COLOR_FOURCC_RGB16,
        .out_color_format = ESP_COLOR_FOURCC_RGB16,
        .num_fbs = 2,
        .video_timing = {
            .h_size = (uint32_t) config->width,
            .v_size = (uint32_t) config->height,
            BOARD_IO_SYNC_FIELDS(driven.sync),
        },
    };
    esp_lcd_panel_dev_config_t device = {
        .reset_gpio_num = config->reset_gpio,
        .rgb_ele_order = config->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_GOTO_ON_ERROR(create(driven.kind, config, driven.override, io, bus, &dpi, &device, panel), fail, TAG, "the %s",
                      driven.controller);
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(*panel), fail, TAG, "panel reset");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(*panel), fail, TAG, "panel init");
#if CONFIG_BOARD_IO_DSI_PANEL_ID
    free(driven.glass_steps);   /* the driver reads its init during esp_lcd_panel_init() only */
    driven.glass_steps = NULL;
#endif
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
    ESP_LOGI(TAG, "dsi panel scanning: %s %dx%d, %d lanes at %d Mbps, dpi %d Hz", driven.controller, config->width,
             config->height, config->lanes, config->lane_mbps, driven.pclk_hz);
    s_driven = driven.controller;
    *command_io = io;
    s_ldo = ldo;
    s_bus = bus;
    return ESP_OK;

fail:
#if CONFIG_BOARD_IO_DSI_PANEL_ID
    free(driven.glass_steps);
#endif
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
static volatile int s_parts_left;   /* PPA transactions of this copy still running */
/* @req HW-95. Squeezing in strips of 16 logical lines (columns at 0 and 180, rows at 90 and 270): where each starts on
 * the glass's columns, unturned, and its scale. */
static const uint16_t *s_strip_starts;
static const uint8_t *s_strip_sixteenths;
static int s_source_x, s_source_width;   /* the logical lines of the next draw; width 0: no squeeze */
static int s_block_stride, s_block_offset;   /* the next draw's pixels, when LVGL's columns are its lines; stride 0: none */
static bool s_strips_refused;            /* the PPA refused a run once: the CPU squeezes from then on */
/* @req HW-93. The copy and its fallbacks read this alone: the setters above already describe the next draw while a job runs. */
static struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_draw_bitmap_hook_data_t hook;
    int degrees, stride, offset, source_x, source_width;   /* source_width 0: one copy, else strips */
} s_area;
/* Given while no area is open: draw_bitmap does not wait for the copy before it, so the hook does. */
static StaticSemaphore_t s_area_free_storage;
static SemaphoreHandle_t s_area_free;

/* @req HW-93. The scan-out's frame-to-frame gap, kept by the DMA re-arm interrupt, which runs with the cache off (CONFIG_LCD_DSI_ISR_CACHE_SAFE,
 * display-fleet#2737): a flash write that stalls the re-arm shows as a long gap. */
enum { LATE_FRAME_US = 30000 };   /* one frame is 17.3 ms at 70 MHz */
static volatile int64_t s_frame_last_us;
static volatile uint32_t s_frames, s_frames_late, s_frame_gap_max_us;
/* @req HW-182. The gate a refresh's first copy waits on, given by the frame end below; static, so in the internal RAM the
 * cache-off ISR may touch. */
static board_io_frame_gate_t s_gate;
static StaticSemaphore_t s_frame_end_storage;
static SemaphoreHandle_t s_frame_end;
static volatile uint32_t s_gate_wait_max_us;
static bool s_gate_timeout_said;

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
    BaseType_t woken = pdFALSE;
    board_io_frame_gate_frame_end(&s_gate);   /* @req HW-182 */
    xSemaphoreGiveFromISR(s_frame_end, &woken);
    return woken == pdTRUE;
}

void board_io_dsi_frame_stats(board_io_frame_stats_t *out)
{
    out->frames = s_frames;
    out->late = s_frames_late;
    out->gap_max_us = s_frame_gap_max_us;
    out->gated = s_gate.waits;
    out->gate_wait_max_us = s_gate_wait_max_us;
    out->gate_timeouts = s_gate.timeouts;
    s_frames = s_frames_late = s_frame_gap_max_us = 0;
    s_gate.waits = s_gate_wait_max_us = 0;
}

static bool frame_block(void *unused, uint32_t timeout_us)
{
    (void) unused;
    return xSemaphoreTake(s_frame_end, pdMS_TO_TICKS(timeout_us / 1000)) == pdTRUE;
}

/* @req HW-182. A refresh's first copy starts after the scan-out's next frame end, behind the line that just restarted at the top.
 * Blocks the LVGL task inside its own flush up to one frame (the timeout at most); it would spin in wait_for_flushing() anyway. */
static void copy_waits_for_frame(void)
{
    int64_t asked_us = esp_timer_get_time();
    board_io_frame_gate_result_t result = board_io_frame_gate_pass(&s_gate, frame_block, NULL);
    if (result == BOARD_IO_FRAME_GATE_OPEN) {
        return;
    }
    uint32_t waited_us = (uint32_t) (esp_timer_get_time() - asked_us);
    s_gate_wait_max_us = waited_us > s_gate_wait_max_us ? waited_us : s_gate_wait_max_us;
    if (result == BOARD_IO_FRAME_GATE_TIMED_OUT && !s_gate_timeout_said) {
        s_gate_timeout_said = true;
        ESP_LOGW(TAG, "the scan-out ended no frame in %d ms: this copy starts unsynced and may tear (health dsi_gate's third figure counts each)",
                 BOARD_IO_FRAME_GATE_TIMEOUT_US / 1000);
    }
}

void board_io_dsi_gate_flush(bool ends_refresh)
{
    board_io_frame_gate_flush(&s_gate, ends_refresh);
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

/* @req HW-93. WORKAROUND(esp-idf#19096): dev-only switches of the PPA copy in NVS namespace ppa_dev, read at boot, so one image is bisected without reflashing -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
typedef struct {
    bool guard, timeout, pace;
} ppa_options_t;
static const ppa_options_t DEFAULT_OPTIONS = {.guard = true, .timeout = true, .pace = false};
static ppa_options_t s_options = DEFAULT_OPTIONS;
#define PACE_US 1500
static volatile int64_t s_last_end_us;
static volatile int s_lose_ends;   /* PPADEV lose=N, this boot only: the next N jobs lose their end event, as the fault does */

static bool flag_word(const char *word, const char *name, bool *flag)
{
    size_t length = strlen(name);
    if (strncmp(word, name, length) || word[length] != '=' || (word[length + 1] != '0' && word[length + 1] != '1') || word[length + 2]) {
        return false;
    }
    *flag = word[length + 1] == '1';
    return true;
}

/* `lose` is NULL where the words come from NVS: lose=N is for this boot only. */
static bool options_parse(const char *words, ppa_options_t *options, int *lose)
{
    char copy[64];
    ppa_options_t next = *options;
    strlcpy(copy, words, sizeof copy);
    for (char *rest = NULL, *word = strtok_r(copy, " ", &rest); word; word = strtok_r(NULL, " ", &rest)) {
        if (lose && !strncmp(word, "lose=", 5) && word[5] >= '0' && word[5] <= '9') {
            *lose = atoi(word + 5);
        } else if (!flag_word(word, "guard", &next.guard) && !flag_word(word, "timeout", &next.timeout) && !flag_word(word, "pace", &next.pace)) {
            return false;
        }
    }
    *options = next;
    return true;
}

static void options_text(const ppa_options_t *options, char *out, size_t size)
{
    snprintf(out, size, "guard=%d timeout=%d pace=%d", options->guard, options->timeout, options->pace);
}

static ppa_options_t options_stored(void)
{
    ppa_options_t stored = DEFAULT_OPTIONS;
    nvs_handle_t handle;
    char text[64];
    size_t size = sizeof text;
    if (nvs_open("ppa_dev", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_str(handle, "opt", text, &size) == ESP_OK) {
            options_parse(text, &stored, NULL);
        }
        nvs_close(handle);
    }
    return stored;
}

/* @req HW-93. WORKAROUND(esp-idf#19096): what the boot before did with the PPA, kept in RTC memory because a hang leaves no log -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
typedef struct {
    uint32_t magic, stage, submitted, ended;
    int32_t box[4];
} ppa_crumb_t;
enum { CRUMB_MAGIC = 0x50504131, STAGE_READY = 1, STAGE_IN_FLIGHT, STAGE_ENDED, STAGE_TIMED_OUT };
static RTC_NOINIT_ATTR ppa_crumb_t s_crumb;
static char s_previous[96] = "none";

static bool crumb_start(void)
{
    bool unfinished = s_crumb.magic == CRUMB_MAGIC && (s_crumb.stage == STAGE_READY || s_crumb.stage == STAGE_IN_FLIGHT);
    if (s_crumb.magic == CRUMB_MAGIC) {
        snprintf(s_previous, sizeof s_previous, "stage %u (1 ready, 2 job in flight, 3 ended, 4 timed out) submitted %u ended %u box %d,%d-%d,%d",
                 (unsigned) s_crumb.stage, (unsigned) s_crumb.submitted, (unsigned) s_crumb.ended, (int) s_crumb.box[0],
                 (int) s_crumb.box[1], (int) s_crumb.box[2], (int) s_crumb.box[3]);
    }
    s_crumb = (ppa_crumb_t) {.magic = CRUMB_MAGIC, .stage = STAGE_READY};
    return unfinished;
}

bool board_io_dsi_ppa_options(const char *words, char *out, size_t size)
{
    ppa_options_t before = options_stored(), next = before;
    int lose = -1;
    bool ok = options_parse(words, &next, &lose);
    nvs_handle_t handle;
    char stored[64], running[64];
    if (ok && lose >= 0) {
        s_lose_ends = lose;
    }
    if (ok && memcmp(&before, &next, sizeof next)) {
        ok = nvs_open("ppa_dev", NVS_READWRITE, &handle) == ESP_OK;
        if (ok) {
            options_text(&next, stored, sizeof stored);
            ok = nvs_set_str(handle, "opt", stored) == ESP_OK && nvs_commit(handle) == ESP_OK;
            nvs_close(handle);
        }
    }
    options_text(&next, stored, sizeof stored);
    options_text(&s_options, running, sizeof running);
    snprintf(out, size, ok ? "{\"running\":\"%s\",\"next_boot\":\"%s\",\"boot_before\":\"%s\",\"lose_left\":%d}"
                           : "{\"error\":\"guard=0|1 timeout=0|1 pace=0|1 lose=N\",\"running\":\"%s\",\"next_boot\":\"%s\",\"boot_before\":\"%s\",\"lose_left\":%d}",
             running, stored, s_previous, s_lose_ends);
    return ok;
}

/* @req HW-93. WORKAROUND(esp-idf#19096): the watched PPA job's timeout; its end (ISR) and the timeout (esp_timer task) claim s_job, the loser does nothing -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
enum { JOB_IDLE, JOB_RUNNING, JOB_TIMED_OUT };
#define JOB_TIMEOUT_US 400000
#define JOB_SECOND_LOOK_US 100000
static volatile int s_job;
static esp_timer_handle_t s_job_timer;
static int64_t s_job_start_us;
static int64_t s_job_deadline_us;
static bool s_job_second_look;
/* @req HW-93. WORKAROUND(esp-idf#19096): the PPA's retry state -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
static board_io_ppa_recovery_t s_recovery;   /* written by the LVGL task, and by the PPA's ISR on a job's end */
static volatile bool s_reset_due;            /* a job timed out: the next copy resets the PPA path first */
static uint32_t s_recoveries_said;

/* @req HW-93. Submit-to-end time of the PPA jobs since the last read: a histogram of power-of-two microseconds. */
enum { LATENCY_BUCKETS = 16 };
static volatile uint32_t s_latency_bucket[LATENCY_BUCKETS], s_latency_max_us, s_ppa_timeouts, s_ppa_guarded;
static void latency_note(uint32_t us)
{
    int bucket = 0;
    while (bucket < LATENCY_BUCKETS - 1 && (1u << bucket) < us) {
        bucket++;
    }
    s_latency_bucket[bucket]++;
    if (us > s_latency_max_us) {
        s_latency_max_us = us;
    }
}

static bool job_claim(int from, int to)
{
    return __atomic_compare_exchange_n(&s_job, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/* The area is on the glass: the driver reports its draw done, then the next copy may start. */
static bool area_done(void)
{
    bool yield = s_area.hook.on_hook_end(s_area.panel);
    BaseType_t woken = pdFALSE;
    if (xPortInIsrContext()) {
        xSemaphoreGiveFromISR(s_area_free, &woken);
    } else {
        xSemaphoreGive(s_area_free);
    }
    return yield || woken == pdTRUE;
}

/* One part of the copy ended, from the PPA's ISR or the task's held part: the last ends the copy, unless the timeout took it. */
static bool part_ended(void)
{
    if (__atomic_sub_fetch(&s_parts_left, 1, __ATOMIC_ACQ_REL) > 0) {
        return false;
    }
    int state = __atomic_load_n(&s_job, __ATOMIC_ACQUIRE);
    if (state == JOB_TIMED_OUT || (state == JOB_RUNNING && !job_claim(JOB_RUNNING, JOB_IDLE))) {
        return false;
    }
    if (state == JOB_RUNNING) {
        s_last_end_us = esp_timer_get_time();
        s_crumb.stage = STAGE_ENDED;
        s_crumb.ended++;
        board_io_ppa_recovery_ended(&s_recovery);
        latency_note((uint32_t) (s_last_end_us - s_job_start_us));
    }
    return area_done();
}

static bool turn_done(ppa_client_handle_t client, ppa_event_data_t *event, void *unused)
{
    (void) client;
    (void) event;
    (void) unused;
    return part_ended();
}

/* WORKAROUND(esp-idf#19096): a P4 job can lose its 2D-DMA end event with output rearrangement on, so the build switches that off for every
 * job (CMakeLists.txt); the job timeout and ppa_dead below guard the rest -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */

/* The landed area's pixels from LVGL's buffer, glass row by glass row; only the lines written go back to PSRAM. @req HW-93 */
static void copy_by_cpu(void)
{
    const esp_lcd_draw_bitmap_hook_data_t *hook = &s_area.hook;
    int degrees = s_area.degrees;
    const uint16_t *source = (const uint16_t *) hook->src_data + s_area.offset;
    uint16_t *frame = hook->dst_data;
    int landed_width = hook->dst_x_end - hook->dst_x_start, landed_height = hook->dst_y_end - hook->dst_y_start;
    int stride = s_area.stride ? s_area.stride : (degrees % 180 ? landed_height : landed_width);
    bool whole_rows = landed_width * 4 >= hook->dst_x_size * 3;
    for (int y = 0; y < landed_height; y++) {
        uint16_t *glass = frame + (size_t) (hook->dst_y_start + y) * hook->dst_x_size + hook->dst_x_start;
        board_io_turn_row(glass, source, stride, landed_width, landed_height, y, degrees);
        if (!whole_rows) {
            esp_cache_msync(glass, (size_t) landed_width * sizeof *glass, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        }
    }
    if (whole_rows) {
        esp_cache_msync(frame + (size_t) hook->dst_y_start * hook->dst_x_size,
                        (size_t) landed_height * hook->dst_x_size * sizeof *frame,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
}

/* @req HW-93. The first timeout says, as numbers: the engine's busy flag and queue depth, and each 2D-DMA channel's state, reset-available bit,
 * peripheral select and conf0. An idle channel with a queued job is a lost end, an idle engine with one a stranded queue, reset-available 0 an
 * AXI request that never answered (esp-idf#19108). */
static void channels_say(void)
{
    static bool said;
    if (said || !s_turner) {
        return;
    }
    said = true;
    ppa_engine_t *engine = s_turner->engine;
    int queued = 0;
    ppa_trans_t *job;
    portENTER_CRITICAL(&engine->spinlock);
    bool busy = engine->busy;
    STAILQ_FOREACH(job, &engine->trans_stailq, entry) {
        queued++;
    }
    portEXIT_CRITICAL(&engine->spinlock);
    ESP_LOGE(TAG, "2D-DMA at the first timeout: engine busy %d queued %d", busy, queued);
    dma2d_dev_t *dev = DMA2D_LL_GET_HW(0);
    for (int channel = 0; channel < DMA2D_LL_GET(RX_CHANS_PER_INST); channel++) {
        ESP_LOGE(TAG, "2D-DMA rx%d state %d reset_avail %d peri_sel %d conf0 0x%08x", channel, dev->in_channel[channel].in_state.in_state_chn,
                 dev->in_channel[channel].in_state.in_reset_avail_chn, dev->in_channel[channel].in_peri_sel.in_peri_sel_chn,
                 (unsigned) dev->in_channel[channel].in_conf0.val);
    }
    for (int channel = 0; channel < DMA2D_LL_GET(TX_CHANS_PER_INST); channel++) {
        ESP_LOGE(TAG, "2D-DMA tx%d state %d reset_avail %d peri_sel %d conf0 0x%08x", channel, dev->out_channel[channel].out_state.out_state_chn,
                 dev->out_channel[channel].out_state.out_reset_avail_chn, dev->out_channel[channel].out_peri_sel.out_peri_sel_chn,
                 (unsigned) dev->out_channel[channel].out_conf0.val);
    }
}

static void area_by_cpu(void);

/* @req HW-93. WORKAROUND(esp-idf#19096): the PPA did not end an area in time: the CPU copies it, and the next copy resets the PPA path -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
static void job_timeout(void *unused)
{
    (void) unused;
    int64_t now = esp_timer_get_time();
    if (now < s_job_deadline_us - 50000 || __atomic_load_n(&s_job, __ATOMIC_ACQUIRE) != JOB_RUNNING) {
        return;   /* an expiry left over from an earlier job, or the job just ended */
    }
    if (!s_job_second_look) {   /* tasks stood still while flash was written: the end may be queued behind this task, so look once more */
        s_job_second_look = true;
        s_job_deadline_us = now + JOB_SECOND_LOOK_US;
        esp_timer_start_once(s_job_timer, JOB_SECOND_LOOK_US);
        return;
    }
    if (!job_claim(JOB_RUNNING, JOB_TIMED_OUT)) {
        return;
    }
    s_reset_due = true;
    s_crumb.stage = STAGE_TIMED_OUT;
    channels_say();
    s_ppa_timeouts++;
    ESP_LOGE(TAG, "ppa job timed out after %d ms, box %d,%d-%d,%d, latency max %u us: the CPU copies it and the PPA path is reset before the next area",
             (int) ((now - s_job_start_us) / 1000), s_area.hook.dst_x_start, s_area.hook.dst_y_start, s_area.hook.dst_x_end,
             s_area.hook.dst_y_end, (unsigned) s_latency_max_us);
    __atomic_store_n(&s_parts_left, 0, __ATOMIC_RELEASE);
    area_by_cpu();
    area_done();
}

void board_io_dsi_ppa_stats(board_io_ppa_stats_t *out)
{
    uint32_t jobs = 0, seen = 0;
    for (int bucket = 0; bucket < LATENCY_BUCKETS; bucket++) {
        jobs += s_latency_bucket[bucket];
    }
    out->p99_us = 0;
    for (int bucket = 0; bucket < LATENCY_BUCKETS && jobs; bucket++) {
        seen += s_latency_bucket[bucket];
        s_latency_bucket[bucket] = 0;
        if (!out->p99_us && seen * 100 >= jobs * 99) {
            out->p99_us = 1u << bucket;
        }
    }
    out->jobs = jobs;
    out->max_us = s_latency_max_us;
    out->timeouts = s_ppa_timeouts;
    out->guarded = s_ppa_guarded;
    out->recoveries = s_recovery.recoveries;
    out->backoff_ms = s_recovery.backoff_ms;
    s_latency_max_us = 0;
}

bool board_io_dsi_ppa_dead(void)
{
    return s_recovery.dead;
}

/* @req HW-93. WORKAROUND(esp-idf#19096): IDF cannot drop a job whose end never came (unregistering a client with a job pending is refused), so the
 * hung job is ended in the 2D-DMA, handed back to its client and the engine freed. The PPA and DMA channels reset themselves at each job's
 * start. For the LVGL task between two flushes: no job is in flight, none can be started meanwhile. False: the path is not clean. */
static bool ppa_reset(void)
{
    ppa_client_t *client = s_turner;
    ppa_engine_t *engine = client->engine;
    portENTER_CRITICAL(&engine->spinlock);
    ppa_trans_t *hung = STAILQ_FIRST(&engine->trans_stailq);
    portEXIT_CRITICAL(&engine->spinlock);
    if (!hung) {
        return true;   /* the end came late and the driver cleaned up */
    }
    bool yield = false;
    if (dma2d_force_end(hung->dma_trans_placeholder, &yield) != ESP_OK) {
        return false;
    }
    vTaskDelay(1);   /* an end that won the claim finishes its clean-up in its ISR */
    bool freed = false;
    for (;;) {
        portENTER_CRITICAL(&engine->spinlock);
        ppa_trans_t *job = STAILQ_FIRST(&engine->trans_stailq);
        if (job == hung || (job && freed)) {
            STAILQ_REMOVE_HEAD(&engine->trans_stailq, entry);
        } else {
            if (freed) {
                engine->busy = false;   /* the queue is empty and nothing runs: the next submit starts at once */
            }
            job = NULL;   /* gone, or the end's ISR moved on to a job that runs */
        }
        portEXIT_CRITICAL(&engine->spinlock);
        if (!job) {
            break;
        }
        portENTER_CRITICAL(&job->client->spinlock);
        job->client->trans_cnt--;
        portEXIT_CRITICAL(&job->client->spinlock);
        xQueueSend(job->client->trans_elm_ptr_queue, &job, 0);
        freed = true;
    }
    if (freed) {
#if CONFIG_PM_ENABLE
        esp_pm_lock_release(engine->pm_lock);
#endif
    }
    return true;
}

/* @req HW-93. WORKAROUND(esp-idf#19096): before each copy: say a recovery, and after a timeout reset the path and start the back-off. */
static void ppa_mend(void)
{
    if (s_recovery.recoveries != s_recoveries_said) {
        s_recoveries_said = s_recovery.recoveries;
        ESP_LOGW(TAG, "the PPA ended a job again: recovery %u", (unsigned) s_recoveries_said);
    }
    if (!s_reset_due) {
        return;
    }
    s_reset_due = false;
    if (!s_turner || !ppa_reset()) {
        s_recovery.dead = true;
        ESP_LOGE(TAG, "the PPA path could not be reset: the CPU copies every flush until reboot");
        return;
    }
    job_claim(JOB_TIMED_OUT, JOB_IDLE);
    board_io_ppa_recovery_failed(&s_recovery, esp_timer_get_time());
    if (s_recovery.dead) {
        ESP_LOGE(TAG, "the PPA hung %d times in %d minutes: the CPU copies every flush until reboot", BOARD_IO_PPA_FAILURES_MAX,
                 (int) (BOARD_IO_PPA_FAILURE_WINDOW_US / 60000000));
    } else {
        ESP_LOGW(TAG, "the PPA path is reset: the CPU copies for %u ms, then the PPA is tried again", (unsigned) s_recovery.backoff_ms);
    }
}

/* True while the CPU copies for the PPA: latched dead, or inside a back-off. */
static bool ppa_paused(void)
{
    return (s_recovery.dead || s_recovery.backoff_ms) && board_io_ppa_recovery_paused(&s_recovery, esp_timer_get_time());
}

/* PPADEV lose=N: the 2D-DMA's end interrupt is masked right after the job starts, so the job finishes and its end is never heard. */
static void end_event_lose(void)
{
    for (int channel = 0; channel < DMA2D_LL_GET(RX_CHANS_PER_INST); channel++) {
        dma2d_ll_rx_enable_interrupt(DMA2D_LL_GET_HW(0), (uint32_t) channel, UINT32_MAX, false);
    }
}

/* @req HW-95. Glass column of the strips from `start` to `end`: 90 and 180 land from the frame's far end. */
static int strip_glass_x(const esp_lcd_draw_bitmap_hook_data_t *hook, int start, int end, int degrees)
{
    return degrees == 90 || degrees == 180 ? hook->dst_x_size - end : start;
}

/* @req HW-95. One strip squeezed (nearest line) and turned on the CPU, where the PPA refused. A line is a source column
 * at 0 and 180 and a source row at 90 and 270; the landed rows are the other axis. */
static void strip_by_cpu(int strip)
{
    const esp_lcd_draw_bitmap_hook_data_t *hook = &s_area.hook;
    int degrees = s_area.degrees;
    const uint16_t *source = hook->src_data;
    uint16_t *frame = hook->dst_data;
    bool quarter = degrees % 180;
    int rows = hook->dst_y_end - hook->dst_y_start;
    int in_x = strip * 16 - s_area.source_x, in_width = s_area.source_x + s_area.source_width - strip * 16;
    in_width = in_width > 16 ? 16 : in_width;
    int start = s_strip_starts[strip], out = s_strip_starts[strip + 1] - start;
    for (int line = 0; line < rows; line++) {
        int frame_row = degrees == 180 || degrees == 270 ? hook->dst_y_end - 1 - line : hook->dst_y_start + line;
        for (int column = 0; column < out; column++) {
            int from = in_x + (2 * column + 1) * in_width / (2 * out);
            int glass_x = degrees == 90 || degrees == 180 ? hook->dst_x_size - 1 - start - column : start + column;
            frame[(size_t) frame_row * hook->dst_x_size + glass_x] =
                quarter ? source[(size_t) from * rows + line] : source[(size_t) line * s_area.source_width + from];
        }
    }
}

static void strips_written_back(void)
{
    const esp_lcd_draw_bitmap_hook_data_t *hook = &s_area.hook;
    uint16_t *frame = hook->dst_data;
    esp_cache_msync(frame + (size_t) hook->dst_y_start * hook->dst_x_size, (size_t) (hook->dst_y_end - hook->dst_y_start) * hook->dst_x_size * 2,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* The whole open area on the CPU, whole or in strips. */
static void area_by_cpu(void)
{
    if (!s_area.source_width) {
        copy_by_cpu();
        return;
    }
    for (int strip = (s_area.source_x + 15) / 16; strip * 16 < s_area.source_x + s_area.source_width; strip++) {
        strip_by_cpu(strip);
    }
    strips_written_back();
}

/* The PPA's output: the framebuffer, written from column `x` and row `y`. */
static ppa_out_pic_blk_config_t framebuffer_block(const esp_lcd_draw_bitmap_hook_data_t *hook, int x, int y)
{
    return (ppa_out_pic_blk_config_t) {.buffer = hook->dst_data,
                                       .buffer_size = (uint32_t) hook->dst_x_size * hook->dst_y_size * hook->bits_per_pixel / 8,
                                       .pic_w = hook->dst_x_size, .pic_h = hook->dst_y_size, .block_offset_x = x,
                                       .block_offset_y = y, .srm_cm = PPA_SRM_COLOR_MODE_RGB565};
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
           s_area.source_x + s_area.source_width - (end + 1) * 16 >= 16) {
        end++;
    }
    return end;
}

/* Said once per refusal; only an invalid argument would recur every flush, and gives the PPA up where `may_stop`, anything else costs
 * this run the CPU. */
static bool ppa_refused(const char *what, esp_err_t result, bool may_stop)
{
    bool stops = may_stop && result == ESP_ERR_INVALID_ARG;
    ESP_LOGW(TAG, "the PPA refused %s (%s): the CPU takes it %s", what, esp_err_to_name(result), stops ? "from now on" : "this time");
    return stops;
}

/* The driver's own copy stays where our hooks could not be set. */
static const char *driver_copies(const char *what, esp_err_t result)
{
    ESP_LOGW(TAG, "no %s (%s): draw_bitmap copies as the driver does", what, esp_err_to_name(result));
    return NULL;
}

/* @req HW-95. The PPA's job for strips `strip`..`end` (`in_width` lines of the source): scaled along the source's columns at
 * 0 and 180 and along its rows at 90 and 270, where the landed rows are the source's other axis. */
static ppa_srm_oper_config_t strip_run(int strip, int end, int in_width)
{
    const esp_lcd_draw_bitmap_hook_data_t *hook = &s_area.hook;
    int degrees = s_area.degrees;
    bool quarter = degrees % 180;
    int rows = hook->dst_y_end - hook->dst_y_start, in_x = strip * 16 - s_area.source_x;
    float scale = s_strip_sixteenths[strip] / 16.0f;
    return (ppa_srm_oper_config_t) {
        .in = {.buffer = hook->src_data, .pic_w = quarter ? rows : s_area.source_width, .pic_h = quarter ? s_area.source_width : rows,
               .block_w = quarter ? rows : in_width, .block_h = quarter ? in_width : rows,
               .block_offset_x = quarter ? 0 : in_x, .block_offset_y = quarter ? in_x : 0,
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = framebuffer_block(hook, strip_glass_x(hook, s_strip_starts[strip], s_strip_starts[end + 1], degrees), hook->dst_y_start),
        .rotation_angle = ppa_angle(degrees),
        .scale_x = quarter ? 1.0f : scale,
        .scale_y = quarter ? scale : 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
}

/* @req HW-93. WORKAROUND(esp-idf#19096): a guarded quarter turn keeps stretched strips off the PPA, as no board run has covered scaled jobs -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
static bool strips_take_ppa(int degrees)
{
    bool usable = s_turner && !s_strips_refused && !ppa_paused(), guarded = s_options.guard && degrees % 180;
    s_ppa_guarded += guarded && usable;
    return usable && !guarded;
}

/* @req HW-93. The area about to be submitted: its start for the latency, the RTC breadcrumb. job_watch() follows its last submit. */
static void job_arm(void)
{
    if (s_options.pace) {   /* leave the scan-out its bursts between two jobs */
        int64_t wait = PACE_US - (esp_timer_get_time() - s_last_end_us);
        if (wait > 0 && wait <= PACE_US) {
            esp_rom_delay_us((uint32_t) wait);
        }
    }
    esp_timer_stop(s_job_timer);   /* an expiry already queued is told apart by its age */
    s_job_start_us = esp_timer_get_time();
    s_job_deadline_us = s_job_start_us + JOB_TIMEOUT_US;
    s_job_second_look = false;
    s_crumb.stage = STAGE_IN_FLIGHT;
    s_crumb.submitted++;
    s_crumb.box[0] = s_area.hook.dst_x_start, s_crumb.box[1] = s_area.hook.dst_y_start;
    s_crumb.box[2] = s_area.hook.dst_x_end, s_crumb.box[3] = s_area.hook.dst_y_end;
    __atomic_store_n(&s_job, JOB_RUNNING, __ATOMIC_RELEASE);
}

/* The timeout starts once every job is queued, so it cannot hand the area back while jobs are still being added. */
static void job_watch(void)
{
    if (s_lose_ends > 0) {   /* PPADEV lose=N */
        s_lose_ends--;
        end_event_lose();
    }
    if (s_options.timeout) {
        esp_timer_start_once(s_job_timer, JOB_TIMEOUT_US);
    }
}

/* Nothing was queued after all: the armed area is no job. */
static void job_disarm(void)
{
    esp_timer_stop(s_job_timer);
    __atomic_store_n(&s_job, JOB_IDLE, __ATOMIC_RELEASE);
    s_crumb.submitted--;
    s_crumb.stage = s_crumb.ended ? STAGE_ENDED : STAGE_READY;
}

/* @req HW-95. The logical area in strips: each run of whole strips at one scale is scaled onto its columns and turned
 * by the PPA in one transaction (scaled along the source's rows at 90 and 270), all under one job timeout, the copy done when the
 * last reports. A run the PPA refuses, and every later one, goes to the CPU strip by strip. */
static void strips_copy(void)
{
    int first = s_area.source_x / 16, last = (s_area.source_x + s_area.source_width - 1) / 16;
    __atomic_store_n(&s_parts_left, 1, __ATOMIC_RELEASE);   /* held until every run is queued */
    bool cpu_touched = false, armed = false;
    int queued = 0;
    for (int strip = first; strip <= last;) {
        int in_x = strip * 16 - s_area.source_x;
        int end = run_end(strip, last);
        int in_width = s_area.source_x + s_area.source_width - strip * 16;
        in_width = in_width > (end - strip + 1) * 16 ? (end - strip + 1) * 16 : in_width;
        if (in_x < 0 || in_width <= 0) {
            strip = end + 1;   /* off the strip grid: nothing to copy */
            continue;
        }
        if (strips_take_ppa(s_area.degrees)) {
            if (!armed) {
                job_arm();
                armed = true;
            }
            ppa_srm_oper_config_t squeeze = strip_run(strip, end, in_width);
            __atomic_add_fetch(&s_parts_left, 1, __ATOMIC_ACQ_REL);
            esp_err_t result = ppa_do_scale_rotate_mirror(s_turner, &squeeze);
            if (result == ESP_OK) {
                queued++;
                strip = end + 1;
                continue;
            }
            __atomic_sub_fetch(&s_parts_left, 1, __ATOMIC_ACQ_REL);
            s_strips_refused = ppa_refused("strips", result, true) || s_strips_refused;
        }
        for (; strip <= end; strip++) {
            strip_by_cpu(strip);
        }
        cpu_touched = true;
    }
    if (cpu_touched) {
        strips_written_back();
    }
    if (queued) {
        job_watch();
        part_ended();   /* the held one */
        return;
    }
    if (armed) {
        job_disarm();
    }
    __atomic_store_n(&s_parts_left, 0, __ATOMIC_RELEASE);
    area_done();   /* not part_ended(): a PPA latched dead keeps s_job timed out */
}

/* @req HW-93. The whole area's job: LVGL's pixels, turned, onto their place in the framebuffer. draw_bitmap derives the source's shape
 * from the landed area, which a quarter turn transposes: undone here. */
static ppa_srm_oper_config_t area_job(void)
{
    const esp_lcd_draw_bitmap_hook_data_t *hook = &s_area.hook;
    int degrees = s_area.degrees;
    int landed_width = hook->dst_x_end - hook->dst_x_start, landed_height = hook->dst_y_end - hook->dst_y_start;
    int source_width = degrees % 180 ? landed_height : landed_width, source_height = degrees % 180 ? landed_width : landed_height;
    return (ppa_srm_oper_config_t) {
        .in = {.buffer = hook->src_data, .pic_w = (uint32_t) (s_area.stride ? s_area.stride : source_width),
               .pic_h = (uint32_t) source_height, .block_w = (uint32_t) source_width, .block_h = (uint32_t) source_height,
               .block_offset_x = (uint32_t) s_area.offset, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = framebuffer_block(hook, hook->dst_x_start, hook->dst_y_start),
        .rotation_angle = ppa_angle(degrees),
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
}

/* @req HW-93. The area as one watched job; the held part keeps the copy open until the timeout runs. A refused area goes to the CPU. */
static void area_by_ppa(void)
{
    ppa_srm_oper_config_t copy = area_job();
    __atomic_store_n(&s_parts_left, 2, __ATOMIC_RELEASE);
    job_arm();
    esp_err_t result = ppa_do_scale_rotate_mirror(s_turner, &copy);
    if (result == ESP_OK) {
        job_watch();
        part_ended();   /* the held one */
        return;
    }
    job_disarm();
    __atomic_store_n(&s_parts_left, 0, __ATOMIC_RELEASE);
    copy_by_cpu();
    if (ppa_refused("an area", result, true)) {
        ppa_unregister_client(s_turner);
        s_turner = NULL;
    }
    area_done();
}

static esp_err_t copy_hook(esp_lcd_panel_handle_t panel, const esp_lcd_draw_bitmap_hook_data_t *hook, void *context)
{
    (void) context;
    xSemaphoreTake(s_area_free, portMAX_DELAY);   /* @req HW-93: area_done() gives it back; the job timeout bounds a lost end */
    copy_waits_for_frame();   /* @req HW-182: when it starts, never how it copies */
    ppa_mend();               /* @req HW-93 */
    s_area.panel = panel;
    s_area.hook = *hook;
    s_area.degrees = s_turn_degrees;
    s_area.stride = s_block_stride;
    s_area.offset = s_block_offset;
    s_area.source_x = s_source_x;
    s_area.source_width = s_strip_starts ? s_source_width : 0;
    if (s_area.source_width) {   /* @req HW-95 */
        strips_copy();
        return ESP_OK;
    }
    if (s_turner && !ppa_paused()) {
        area_by_ppa();
        return ESP_OK;
    }
    __atomic_store_n(&s_parts_left, 0, __ATOMIC_RELEASE);   /* no PPA job runs: the stall line must not read a stale count */
    copy_by_cpu();
    area_done();
    return ESP_OK;
}

int board_io_dsi_parts_left(void)
{
    return s_parts_left;
}

const char *board_io_dsi_copy_start(esp_lcd_panel_handle_t panel, board_io_dsi_copied_t copied, void *context, bool allow_ppa)
{
    s_copied = copied;
    s_copied_context = context;
    if (!s_frame_end) {   /* @req HW-182: before frame_done or a copy can take it */
        s_frame_end = xSemaphoreCreateBinaryStatic(&s_frame_end_storage);
    }
    if (!s_area_free) {   /* @req HW-93: before the hook can take it */
        s_area_free = xSemaphoreCreateBinaryStatic(&s_area_free_storage);
        xSemaphoreGive(s_area_free);
    }
    esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_color_trans_done = copy_done, .on_frame_buf_complete = frame_done};
    esp_err_t registered = esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL);
    if (registered != ESP_OK) {
        return driver_copies("copy callback", registered);
    }
    /* @req HW-93. WORKAROUND(esp-idf#19096): a boot after one that never ended a PPA job runs the defaults, so a switch that hangs the boot cannot loop it -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
    s_options = crumb_start() ? DEFAULT_OPTIONS : options_stored();
    /* IDF frees a transaction before its done callback, so a flush LVGL starts from it finds the one */
    ppa_client_config_t client = {.oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1};
    esp_err_t result = ESP_OK;
    if (!allow_ppa) {   /* dsicopy=cpu: s_turner stays NULL */
        ESP_LOGW(TAG, "dsicopy=cpu: no PPA client, the CPU copies each flush");
    } else {
        char text[64];
        options_text(&s_options, text, sizeof text);
        ESP_LOGW(TAG, "PPA workaround for esp-idf#19096 active: client %s, job timeout %d ms, the boot before ended in %s", text, JOB_TIMEOUT_US / 1000,
                 s_previous);
        const esp_timer_create_args_t watch = {.callback = job_timeout, .name = "ppa_job"};
        result = s_job_timer ? ESP_OK : esp_timer_create(&watch, &s_job_timer);
        if (result == ESP_OK) {
            result = ppa_register_client(&client, &s_turner);
        }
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
