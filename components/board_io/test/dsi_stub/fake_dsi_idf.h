/* @req HW-93. What board_io_dsi.c takes from ESP-IDF; test_board_io.py writes each IDF header as an include of this file. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/queue.h>

#define SOC_MIPI_DSI_SUPPORTED 1
#define IRAM_ATTR
#define RTC_NOINIT_ATTR
#define strlcpy fake_strlcpy
size_t fake_strlcpy(char *to, const char *from, size_t size);

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_SUPPORTED 0x106
const char *esp_err_to_name(esp_err_t error);

void fake_log(const char *level, const char *tag, const char *format, ...) __attribute__((format(printf, 3, 4)));
#define ESP_LOGI(tag, ...) fake_log("I", tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) fake_log("W", tag, __VA_ARGS__)
#define ESP_LOGE(tag, ...) fake_log("E", tag, __VA_ARGS__)
#define ESP_GOTO_ON_ERROR(call, label, tag, ...) \
    do {                                         \
        ret = (call);                            \
        if (ret != ESP_OK) {                     \
            ESP_LOGE(tag, __VA_ARGS__);          \
            goto label;                          \
        }                                        \
    } while (0)

/* FreeRTOS, one tick a millisecond */
typedef int BaseType_t;
typedef uint32_t TickType_t;
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(milliseconds) ((TickType_t) (milliseconds))
typedef int portMUX_TYPE;
#define portENTER_CRITICAL(lock) ((void) (lock))
#define portEXIT_CRITICAL(lock) ((void) (lock))
extern int fake_in_isr;   /* set while a PPA end's callback runs */
#define xPortInIsrContext() fake_in_isr
typedef struct {
    int count;
} StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *storage);
BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore);
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t semaphore, BaseType_t *woken);
void vTaskDelay(TickType_t ticks);
typedef struct fake_queue *QueueHandle_t;
BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks);
void esp_rom_delay_us(uint32_t microseconds);

/* esp_timer */
typedef struct fake_timer *esp_timer_handle_t;
typedef struct {
    void (*callback)(void *argument);
    const char *name;
} esp_timer_create_args_t;
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *timer);
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t microseconds);
esp_err_t esp_timer_stop(esp_timer_handle_t timer);
int64_t esp_timer_get_time(void);

#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 1
#define ESP_CACHE_MSYNC_FLAG_UNALIGNED 2
esp_err_t esp_cache_msync(void *address, size_t size, int flags);

/* NVS: nothing is stored */
typedef int nvs_handle_t;
#define NVS_READONLY 0
#define NVS_READWRITE 1
static inline esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle) { (void) name, (void) mode, (void) handle; return ESP_FAIL; }
static inline esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *value, size_t *size) { (void) handle, (void) key, (void) value, (void) size; return ESP_FAIL; }
static inline esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value) { (void) handle, (void) key, (void) value; return ESP_FAIL; }
static inline esp_err_t nvs_commit(nvs_handle_t handle) { (void) handle; return ESP_FAIL; }
static inline void nvs_close(nvs_handle_t handle) { (void) handle; }

/* the DSI bus, the DBI channel, the DPI panel and the vendor drivers */
typedef struct fake_panel *esp_lcd_panel_handle_t;
typedef struct fake_panel_io *esp_lcd_panel_io_handle_t;
typedef bool (*esp_lcd_panel_io_color_trans_done_cb_t)(void);
typedef void *esp_ldo_channel_handle_t;
typedef struct {
    int chan_id, voltage_mv;
} esp_ldo_channel_config_t;
esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *channel);
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t channel);
typedef void *esp_lcd_dsi_bus_handle_t;
typedef struct {
    int bus_id, num_data_lanes, phy_clk_src;
    float lane_bit_rate_mbps;
} esp_lcd_dsi_bus_config_t;
esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t *config, esp_lcd_dsi_bus_handle_t *bus);
esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus);
typedef struct {
    int virtual_channel, lcd_cmd_bits, lcd_param_bits;
} esp_lcd_dbi_io_config_t;
esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t *config, esp_lcd_panel_io_handle_t *io);
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io);
#define ESP_COLOR_FOURCC_RGB16 16
typedef struct {
    int virtual_channel, dpi_clk_src;
    float dpi_clock_freq_mhz;
    int in_color_format, out_color_format, num_fbs;
    struct {
        uint32_t h_size, v_size, hsync_pulse_width, hsync_back_porch, hsync_front_porch, vsync_pulse_width, vsync_back_porch, vsync_front_porch;
    } video_timing;
} esp_lcd_dpi_panel_config_t;
#define LCD_RGB_ELEMENT_ORDER_RGB 0
#define LCD_RGB_ELEMENT_ORDER_BGR 1
typedef struct {
    int reset_gpio_num, rgb_ele_order, bits_per_pixel;
    void *vendor_config;
} esp_lcd_panel_dev_config_t;
esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel);
esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel);
esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel);

#define FAKE_DSI_DRIVER(driver)                                                                                             \
    typedef struct {                                                                                                        \
        int cmd;                                                                                                            \
        const void *data;                                                                                                   \
        size_t data_bytes;                                                                                                  \
        unsigned int delay_ms;                                                                                              \
    } driver##_lcd_init_cmd_t;                                                                                              \
    typedef struct {                                                                                                        \
        const void *init_cmds;                                                                                              \
        uint16_t init_cmds_size;                                                                                            \
        bool init_in_command_mode;                                                                                          \
        struct {                                                                                                            \
            esp_lcd_dsi_bus_handle_t dsi_bus;                                                                               \
            const esp_lcd_dpi_panel_config_t *dpi_config;                                                                   \
            uint8_t lane_num;                                                                                               \
        } mipi_config;                                                                                                      \
        struct {                                                                                                            \
            unsigned use_mipi_interface : 1;                                                                                \
        } flags;                                                                                                            \
    } driver##_vendor_config_t;                                                                                             \
    static inline esp_err_t esp_lcd_new_panel_##driver(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *device, \
                                                       esp_lcd_panel_handle_t *panel)                                       \
    {                                                                                                                       \
        (void) io, (void) device, (void) panel;                                                                             \
        return ESP_ERR_NOT_SUPPORTED;                                                                                       \
    }
FAKE_DSI_DRIVER(ek79007)
FAKE_DSI_DRIVER(jd9365)
FAKE_DSI_DRIVER(jd9165)
FAKE_DSI_DRIVER(ili9881c)
FAKE_DSI_DRIVER(st7703)
FAKE_DSI_DRIVER(st7123)
FAKE_DSI_DRIVER(st7121)
FAKE_DSI_DRIVER(st7701)

typedef struct {
    void *dst_data;
    int dst_x_size, dst_y_size, dst_x_start, dst_y_start, dst_x_end, dst_y_end;
    const void *src_data;
    int src_x_size, src_y_size, src_x_start, src_y_start, src_x_end, src_y_end;
    int bits_per_pixel;
    bool (*on_hook_end)(esp_lcd_panel_handle_t panel);
} esp_lcd_draw_bitmap_hook_data_t;
typedef esp_err_t (*esp_lcd_panel_draw_bitmap_hook_t)(esp_lcd_panel_handle_t panel, const esp_lcd_draw_bitmap_hook_data_t *hook, void *context);
typedef struct {
    esp_lcd_panel_draw_bitmap_hook_t draw_bitmap_hook;
} esp_lcd_panel_hooks_t;
typedef struct {
    int unused;
} esp_lcd_dpi_panel_event_data_t;
typedef bool (*fake_dpi_event_t)(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *event, void *context);
typedef struct {
    fake_dpi_event_t on_color_trans_done, on_frame_buf_complete;
} esp_lcd_dpi_panel_event_callbacks_t;
esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t panel, const esp_lcd_dpi_panel_event_callbacks_t *callbacks, void *context);
esp_err_t esp_lcd_dpi_panel_register_hooks(esp_lcd_panel_handle_t panel, const esp_lcd_panel_hooks_t *hooks, void *context);
esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, uint32_t count, void **first, ...);

/* the PPA driver */
typedef struct ppa_client_s *ppa_client_handle_t;
typedef enum { PPA_OPERATION_SRM } ppa_operation_t;
typedef enum { PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_90, PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_270 } ppa_srm_rotation_angle_t;
#define PPA_SRM_COLOR_MODE_RGB565 0
#define PPA_TRANS_MODE_NON_BLOCKING 1
typedef struct {
    const void *buffer;
    uint32_t pic_w, pic_h, block_w, block_h, block_offset_x, block_offset_y;
    int srm_cm;
} ppa_in_pic_blk_config_t;
typedef struct {
    void *buffer;
    uint32_t buffer_size, pic_w, pic_h, block_offset_x, block_offset_y;
    int srm_cm;
} ppa_out_pic_blk_config_t;
typedef struct {
    ppa_in_pic_blk_config_t in;
    ppa_out_pic_blk_config_t out;
    ppa_srm_rotation_angle_t rotation_angle;
    float scale_x, scale_y;
    int mode;
    void *user_data;
} ppa_srm_oper_config_t;
typedef struct {
    ppa_operation_t oper_type;
    uint32_t max_pending_trans_num;
} ppa_client_config_t;
typedef struct {
    int unused;
} ppa_event_data_t;
typedef bool (*ppa_event_callback_t)(ppa_client_handle_t client, ppa_event_data_t *event, void *user_data);
typedef struct {
    ppa_event_callback_t on_trans_done;
} ppa_event_callbacks_t;
esp_err_t ppa_register_client(const ppa_client_config_t *config, ppa_client_handle_t *client);
esp_err_t ppa_unregister_client(ppa_client_handle_t client);
esp_err_t ppa_client_register_event_callbacks(ppa_client_handle_t client, const ppa_event_callbacks_t *callbacks);
esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t client, const ppa_srm_oper_config_t *config);

/* ppa_priv.h and the 2D-DMA under it, as far as ppa_reset() and channels_say() reach */
typedef struct {
    struct ppa_trans_s *owner;
} dma2d_trans_t;
typedef struct ppa_trans_s {
    STAILQ_ENTRY(ppa_trans_s) entry;
    dma2d_trans_t *dma_trans_placeholder;
    struct ppa_client_s *client;
    ppa_srm_oper_config_t config;
    dma2d_trans_t dma_trans;
    bool used;
} ppa_trans_t;
typedef struct {
    portMUX_TYPE spinlock;
    bool busy;
    STAILQ_HEAD(fake_trans_list, ppa_trans_s) trans_stailq;
} ppa_engine_t;
typedef struct ppa_client_s {
    ppa_engine_t *engine;
    portMUX_TYPE spinlock;
    int trans_cnt;
    QueueHandle_t trans_elm_ptr_queue;
    uint32_t max_pending;
    ppa_event_callback_t done_cb;
} ppa_client_t;
esp_err_t dma2d_force_end(dma2d_trans_t *transaction, bool *need_yield);
typedef struct {
    struct {
        struct { unsigned in_state_chn, in_reset_avail_chn; } in_state;
        struct { unsigned in_peri_sel_chn; } in_peri_sel;
        struct { uint32_t val; } in_conf0;
    } in_channel[2];
    struct {
        struct { unsigned out_state_chn, out_reset_avail_chn; } out_state;
        struct { unsigned out_peri_sel_chn; } out_peri_sel;
        struct { uint32_t val; } out_conf0;
    } out_channel[3];
} dma2d_dev_t;
extern dma2d_dev_t fake_dma2d;
#define DMA2D_LL_GET_HW(group) (&fake_dma2d)
#define DMA2D_LL_GET(what) FAKE_DMA2D_##what
#define FAKE_DMA2D_RX_CHANS_PER_INST 2
#define FAKE_DMA2D_TX_CHANS_PER_INST 3
void dma2d_ll_rx_enable_interrupt(dma2d_dev_t *dev, uint32_t channel, uint32_t mask, bool enable);
