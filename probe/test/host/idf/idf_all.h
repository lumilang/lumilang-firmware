/* The slice of ESP-IDF the probe's sources compile against, declared for a
 * host build. Every function here is implemented by sim_rtos.c or simhw.c
 * against the world model; nothing is a no-op by accident. Field names follow
 * IDF v6.1 so a firmware change that uses a new field breaks this build. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- errors, logging, attributes --------------------------------------- */
typedef int esp_err_t;
#define ESP_OK                          0
#define ESP_FAIL                        (-1)
#define ESP_ERR_NO_MEM                  0x101
#define ESP_ERR_INVALID_ARG             0x102
#define ESP_ERR_INVALID_STATE           0x103
#define ESP_ERR_NOT_FOUND               0x105
#define ESP_ERR_NOT_SUPPORTED           0x106
#define ESP_ERR_TIMEOUT                 0x107
#define ESP_ERR_NVS_NOT_INITIALIZED     0x1101
#define ESP_ERR_NVS_NO_FREE_PAGES       0x110d
#define ESP_ERR_NVS_NEW_VERSION_FOUND   0x1110
#define ESP_ERR_NVS_NOT_FOUND           0x1102
const char *esp_err_to_name(esp_err_t e);
#define ESP_ERROR_CHECK(x) ((void) (x))
#define ESP_LOGE(tag, ...) ((void) (tag))
#define ESP_LOGW(tag, ...) ((void) (tag))
#define ESP_LOGI(tag, ...) ((void) (tag))
#define esp_log_level_set(tag, level) ((void) (tag))
#define RTC_NOINIT_ATTR
#define IRAM_ATTR
#define NOINLINE_ATTR __attribute__((noinline))

/* ---- FreeRTOS: fibers on a virtual clock (sim_rtos.c) ------------------- */
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
typedef void *QueueHandle_t;
typedef void *SemaphoreHandle_t;
typedef void (*TaskFunction_t)(void *);
#define pdTRUE  1
#define pdFALSE 0
#define pdPASS  1
#define pdFAIL  0
#define portMAX_DELAY ((TickType_t) 0xffffffffu)
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) ((TickType_t) (ms))
void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount(void);
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack,
                       void *arg, UBaseType_t prio, TaskHandle_t *out);
void vTaskDelete(TaskHandle_t t);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t);
QueueHandle_t xQueueCreate(UBaseType_t len, UBaseType_t item);
BaseType_t xQueueReceive(QueueHandle_t q, void *out, TickType_t wait);
BaseType_t xQueuePeek(QueueHandle_t q, void *out, TickType_t wait);
BaseType_t xQueueSend(QueueHandle_t q, const void *in, TickType_t wait);
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t init);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait);
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t s, BaseType_t *woken);
#define xSemaphoreCreateBinary() xSemaphoreCreateCounting(1, 0)
#define xSemaphoreGive(s) xSemaphoreGiveFromISR((s), NULL)

/* ---- sdkconfig / soc ------------------------------------------------------ */
#define SOC_LCD_RGB_SUPPORTED 1
#define SOC_LCD_I80_SUPPORTED 1
#define SOC_USB_SERIAL_JTAG_SUPPORTED 1
#define SOC_GPIO_PIN_COUNT 49
#if CONFIG_IDF_TARGET_ESP32P4
#define SOC_MIPI_DSI_SUPPORTED 1
#endif
#define SOC_LCD_I80_SUPPORTED 1

/* ---- chip, efuse, flash, mac, heap ---------------------------------------- */
typedef enum {
    CHIP_ESP32 = 1, CHIP_ESP32S2 = 2, CHIP_ESP32S3 = 9, CHIP_ESP32C3 = 5,
    CHIP_ESP32C6 = 13, CHIP_ESP32H2 = 16,
} esp_chip_model_t;
typedef struct { esp_chip_model_t model; uint32_t features; uint16_t revision;
                 uint8_t cores; } esp_chip_info_t;
void esp_chip_info(esp_chip_info_t *out);
uint32_t esp_efuse_get_pkg_ver(void);
typedef struct { int unused; } esp_efuse_desc_t;
extern const esp_efuse_desc_t *ESP_EFUSE_PSRAM_CAP[], *ESP_EFUSE_PSRAM_VENDOR[],
    *ESP_EFUSE_FLASH_CAP[], *ESP_EFUSE_FLASH_VENDOR[];
esp_err_t esp_efuse_read_field_blob(const esp_efuse_desc_t *field[], void *dst,
                                    size_t bits);
typedef struct esp_flash_s esp_flash_t;
esp_err_t esp_flash_get_physical_size(esp_flash_t *f, uint32_t *size);
esp_err_t esp_flash_get_size(esp_flash_t *f, uint32_t *size);
typedef enum { ESP_MAC_WIFI_STA = 0 } esp_mac_type_t;
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type);
uint32_t esp_get_free_heap_size(void);
size_t esp_psram_get_size(void);
#define MALLOC_CAP_DMA    (1 << 3)
#define MALLOC_CAP_8BIT   (1 << 2)
#define MALLOC_CAP_SPIRAM (1 << 10)
void *heap_caps_malloc(size_t n, uint32_t caps);
size_t heap_caps_get_free_size(uint32_t caps);
size_t heap_caps_get_largest_free_block(uint32_t caps);
void esp_rom_delay_us(uint32_t us);
int64_t esp_timer_get_time(void);

/* ---- gpio ----------------------------------------------------------------- */
typedef int gpio_num_t;
typedef enum {
    GPIO_MODE_DISABLE = 0, GPIO_MODE_INPUT = 1, GPIO_MODE_OUTPUT = 2,
    GPIO_MODE_OUTPUT_OD = 6, GPIO_MODE_INPUT_OUTPUT_OD = 7,
    GPIO_MODE_INPUT_OUTPUT = 3,
} gpio_mode_t;
typedef enum { GPIO_PULLUP_DISABLE = 0, GPIO_PULLUP_ENABLE = 1 } gpio_pullup_t;
typedef enum { GPIO_PULLDOWN_DISABLE = 0, GPIO_PULLDOWN_ENABLE = 1 } gpio_pulldown_t;
typedef enum { GPIO_INTR_DISABLE = 0 } gpio_int_type_t;
typedef enum {
    GPIO_PULLUP_ONLY, GPIO_PULLDOWN_ONLY, GPIO_PULLUP_PULLDOWN, GPIO_FLOATING,
} gpio_pull_mode_t;
typedef enum { GPIO_DRIVE_CAP_0 = 0, GPIO_DRIVE_CAP_1, GPIO_DRIVE_CAP_2,
               GPIO_DRIVE_CAP_3, GPIO_DRIVE_CAP_DEFAULT = 2 } gpio_drive_cap_t;
typedef struct {
    uint64_t pin_bit_mask;
    gpio_mode_t mode;
    gpio_pullup_t pull_up_en;
    gpio_pulldown_t pull_down_en;
    gpio_int_type_t intr_type;
} gpio_config_t;
esp_err_t gpio_config(const gpio_config_t *cfg);
esp_err_t gpio_set_level(int gpio, uint32_t level);
esp_err_t gpio_set_direction(int gpio, gpio_mode_t mode);
int gpio_get_level(int gpio);
esp_err_t gpio_reset_pin(int gpio);
esp_err_t gpio_pullup_en(int gpio);
esp_err_t gpio_pullup_dis(int gpio);
esp_err_t gpio_pulldown_en(int gpio);
esp_err_t gpio_pulldown_dis(int gpio);
esp_err_t gpio_set_drive_capability(int gpio, gpio_drive_cap_t cap);
esp_err_t gpio_get_drive_capability(int gpio, gpio_drive_cap_t *cap);
bool esp_gpio_is_reserved(uint64_t mask);
uint64_t esp_gpio_revoke(uint64_t mask);
#define GPIO_NUM_MAX 49   /* what the simulated GPIO holds, on every chip */
#if CONFIG_IDF_TARGET_ESP32
#define GPIO_IS_VALID_OUTPUT_GPIO(gpio) ((gpio) >= 0 && (gpio) < 34)
#elif CONFIG_IDF_TARGET_ESP32P4
#define GPIO_IS_VALID_OUTPUT_GPIO(gpio) ((gpio) >= 0 && (gpio) < GPIO_NUM_MAX)
#else
#define GPIO_IS_VALID_OUTPUT_GPIO(gpio) ((gpio) >= 0 && (gpio) < GPIO_NUM_MAX && ((gpio) < 22 || (gpio) > 25))
#endif

/* ---- adc ------------------------------------------------------------------ */
typedef enum { ADC_UNIT_1 = 0, ADC_UNIT_2 = 1 } adc_unit_t;
typedef int adc_channel_t;
typedef enum { ADC_ATTEN_DB_0 = 0, ADC_ATTEN_DB_12 = 3 } adc_atten_t;
typedef enum { ADC_BITWIDTH_DEFAULT = 0, ADC_BITWIDTH_12 = 12 } adc_bitwidth_t;
typedef struct adc_oneshot_unit_ctx_t *adc_oneshot_unit_handle_t;
typedef struct { adc_unit_t unit_id; int clk_src; int ulp_mode; } adc_oneshot_unit_init_cfg_t;
typedef struct { adc_atten_t atten; adc_bitwidth_t bitwidth; } adc_oneshot_chan_cfg_t;
esp_err_t adc_oneshot_new_unit(const adc_oneshot_unit_init_cfg_t *c,
                               adc_oneshot_unit_handle_t *out);
esp_err_t adc_oneshot_del_unit(adc_oneshot_unit_handle_t h);
esp_err_t adc_oneshot_io_to_channel(int gpio, adc_unit_t *unit, adc_channel_t *ch);
esp_err_t adc_oneshot_config_channel(adc_oneshot_unit_handle_t h, adc_channel_t ch,
                                     const adc_oneshot_chan_cfg_t *c);
esp_err_t adc_oneshot_read(adc_oneshot_unit_handle_t h, adc_channel_t ch, int *raw);
typedef struct adc_cali_scheme_t *adc_cali_handle_t;
#if CONFIG_IDF_TARGET_ESP32
#define ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED 1
typedef struct { adc_unit_t unit_id; adc_atten_t atten; adc_bitwidth_t bitwidth; uint32_t default_vref; } adc_cali_line_fitting_config_t;
typedef enum {
    ADC_CALI_LINE_FITTING_EFUSE_VAL_EFUSE_VREF, ADC_CALI_LINE_FITTING_EFUSE_VAL_EFUSE_TP, ADC_CALI_LINE_FITTING_EFUSE_VAL_DEFAULT_VREF,
} adc_cali_line_fitting_efuse_val_t;
esp_err_t adc_cali_scheme_line_fitting_check_efuse(adc_cali_line_fitting_efuse_val_t *out);
esp_err_t adc_cali_create_scheme_line_fitting(const adc_cali_line_fitting_config_t *c, adc_cali_handle_t *out);
esp_err_t adc_cali_delete_scheme_line_fitting(adc_cali_handle_t h);
#else
#define ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED 1
typedef struct { adc_unit_t unit_id; int chan; adc_atten_t atten; adc_bitwidth_t bitwidth; } adc_cali_curve_fitting_config_t;
esp_err_t adc_cali_create_scheme_curve_fitting(const adc_cali_curve_fitting_config_t *c, adc_cali_handle_t *out);
esp_err_t adc_cali_delete_scheme_curve_fitting(adc_cali_handle_t h);
#endif
esp_err_t adc_cali_raw_to_voltage(adc_cali_handle_t h, int raw, int *mv);

/* ---- i2c ------------------------------------------------------------------ */
typedef int i2c_port_num_t;
typedef enum { I2C_CLK_SRC_DEFAULT = 0 } i2c_clock_source_t;
typedef enum { I2C_ADDR_BIT_LEN_7 = 0 } i2c_addr_bit_len_t;
typedef struct i2c_master_bus_t *i2c_master_bus_handle_t;
typedef struct i2c_master_dev_t *i2c_master_dev_handle_t;
typedef struct {
    i2c_port_num_t i2c_port;
    int sda_io_num, scl_io_num;
    i2c_clock_source_t clk_source;
    uint8_t glitch_ignore_cnt;
    int intr_priority;
    size_t trans_queue_depth;
    struct { uint32_t enable_internal_pullup : 1; } flags;
} i2c_master_bus_config_t;
typedef struct {
    i2c_addr_bit_len_t dev_addr_length;
    uint16_t device_address;
    uint32_t scl_speed_hz;
} i2c_device_config_t;
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c,
                             i2c_master_bus_handle_t *out);
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t b);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t b, uint16_t addr, int timeout_ms);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b,
                                    const i2c_device_config_t *c,
                                    i2c_master_dev_handle_t *out);
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d);
esp_err_t i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *buf, size_t n,
                             int timeout_ms);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *bytes, size_t count, int timeout_ms);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *bytes, size_t count, uint8_t *read,
                                      size_t read_count, int timeout_ms);

/* ---- spi ------------------------------------------------------------------ */
typedef enum { SPI1_HOST = 0, SPI2_HOST = 1, SPI3_HOST = 2 } spi_host_device_t;
typedef enum { SPI_DMA_DISABLED = 0, SPI_DMA_CH_AUTO = 3 } spi_dma_chan_t;
typedef struct {
    int mosi_io_num, miso_io_num, sclk_io_num, quadwp_io_num, quadhd_io_num;
    int data0_io_num, data1_io_num, data2_io_num, data3_io_num;   /* board_io's QSPI bus; the sim drives none */
    int max_transfer_sz;
    uint32_t flags;
} spi_bus_config_t;
#define SPICOMMON_BUSFLAG_QUAD 1
esp_err_t spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *c,
                             spi_dma_chan_t dma);
esp_err_t spi_bus_free(spi_host_device_t host);
/* @req HW-87: an SPI device on the display's bus, for xpt2046.c; the sim has none. */
typedef struct spi_device_s *spi_device_handle_t;
typedef struct {
    int clock_speed_hz, mode, spics_io_num, queue_size;
} spi_device_interface_config_t;
#define SPI_TRANS_USE_RXDATA (1 << 2)
#define SPI_TRANS_USE_TXDATA (1 << 3)
typedef struct {
    uint32_t flags;
    size_t length;
    uint8_t tx_data[4], rx_data[4];
} spi_transaction_t;
esp_err_t spi_bus_add_device(spi_host_device_t host, const spi_device_interface_config_t *config,
                             spi_device_handle_t *out);
esp_err_t spi_bus_remove_device(spi_device_handle_t device);
esp_err_t spi_device_transmit(spi_device_handle_t device, spi_transaction_t *transaction);

/* ---- uart / usb console ----------------------------------------------------- */
typedef int uart_port_t;
#define UART_NUM_0 0
esp_err_t uart_driver_install(uart_port_t p, int rx, int tx, int qsize,
                              QueueHandle_t *q, int flags);
int uart_read_bytes(uart_port_t p, void *buf, uint32_t len, TickType_t wait);
typedef struct { uint32_t tx_buffer_size, rx_buffer_size; } usb_serial_jtag_driver_config_t;
#define USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT() {.tx_buffer_size = 256, .rx_buffer_size = 256}
bool usb_serial_jtag_is_driver_installed(void);
esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *c);
int usb_serial_jtag_read_bytes(void *buf, uint32_t len, TickType_t wait);

/* ---- nvs ------------------------------------------------------------------ */
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY = 0, NVS_READWRITE = 1 } nvs_open_mode_t;
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out);
esp_err_t nvs_erase_all(nvs_handle_t h);
esp_err_t nvs_set_i32(nvs_handle_t h, const char *k, int32_t v);
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v);
esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v);
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *out, size_t *length);
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k);
esp_err_t nvs_commit(nvs_handle_t h);
void nvs_close(nvs_handle_t h);

/* ---- esp_lcd ------------------------------------------------------------- */
typedef struct sim_lcd_io *esp_lcd_panel_io_handle_t;
/* The two members board_io sets itself, then what the fakes keep. */
typedef struct sim_lcd_panel {
    esp_err_t (*disp_on_off)(struct sim_lcd_panel *panel, bool on);
    void *user_data;
    const char *driver;
    bool bgr;
} esp_lcd_panel_t;
typedef esp_lcd_panel_t *esp_lcd_panel_handle_t;
typedef struct sim_lcd_i80 *esp_lcd_i80_bus_handle_t;
typedef int esp_lcd_spi_bus_handle_t;
typedef struct { int unused; } esp_lcd_panel_io_event_data_t;
typedef bool (*esp_lcd_panel_io_color_trans_done_cb_t)(esp_lcd_panel_io_handle_t io,
                                                      esp_lcd_panel_io_event_data_t *ev,
                                                      void *ctx);
typedef struct { esp_lcd_panel_io_color_trans_done_cb_t on_color_trans_done; } esp_lcd_panel_io_callbacks_t;
esp_err_t esp_lcd_panel_io_register_event_callbacks(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_io_callbacks_t *callbacks, void *ctx);
typedef enum { LCD_CLK_SRC_DEFAULT = 0 } lcd_clock_source_t;
typedef enum { LCD_RGB_ELEMENT_ORDER_RGB = 0, LCD_RGB_ELEMENT_ORDER_BGR = 1 } lcd_rgb_element_order_t;
#define ESP_COLOR_FOURCC_RGB16 0x50424752u

typedef struct {
    int cs_gpio_num, dc_gpio_num, spi_mode;
    unsigned pclk_hz;
    size_t trans_queue_depth;
    esp_lcd_panel_io_color_trans_done_cb_t on_color_trans_done;
    void *user_ctx;
    int lcd_cmd_bits, lcd_param_bits;
    struct { unsigned quad_mode : 1; unsigned sio_mode : 1; } flags;
} esp_lcd_panel_io_spi_config_t;
esp_err_t esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus,
                                   const esp_lcd_panel_io_spi_config_t *c,
                                   esp_lcd_panel_io_handle_t *out);

typedef struct {
    int dc_gpio_num, wr_gpio_num;
    lcd_clock_source_t clk_src;
    int data_gpio_nums[24];
    size_t bus_width, max_transfer_bytes;
} esp_lcd_i80_bus_config_t;
esp_err_t esp_lcd_new_i80_bus(const esp_lcd_i80_bus_config_t *c,
                              esp_lcd_i80_bus_handle_t *out);
esp_err_t esp_lcd_del_i80_bus(esp_lcd_i80_bus_handle_t b);
#include "esp_lcd_io_i80_config.h"

typedef struct {
    uint32_t dev_addr;
    esp_lcd_panel_io_color_trans_done_cb_t on_color_trans_done;
    void *user_ctx;
    size_t control_phase_bytes;
    unsigned dc_bit_offset;
    int lcd_cmd_bits, lcd_param_bits;
    struct { unsigned dc_low_on_data : 1, disable_control_phase : 1; } flags;
    uint32_t scl_speed_hz;
    int transaction_timeout_ms;
} esp_lcd_panel_io_i2c_config_t;
esp_err_t esp_lcd_new_panel_io_i2c(i2c_master_bus_handle_t bus,
                                   const esp_lcd_panel_io_i2c_config_t *c,
                                   esp_lcd_panel_io_handle_t *out);
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io);
esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *parameters, size_t size);
esp_err_t esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t io, int command, void *parameters, size_t size);

typedef struct {
    int reset_gpio_num;
    lcd_rgb_element_order_t rgb_ele_order;
    uint32_t bits_per_pixel;
    struct { unsigned reset_active_high : 1; } flags;
    void *vendor_config;
} esp_lcd_panel_dev_config_t;
esp_err_t esp_lcd_new_panel_ili9341(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *c,
                                    esp_lcd_panel_handle_t *out);
esp_err_t esp_lcd_new_panel_st7789(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out);
esp_err_t esp_lcd_new_panel_st7796(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out);
esp_err_t esp_lcd_new_panel_gc9a01(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out);
esp_err_t esp_lcd_new_panel_ili9488(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *c,
                                    size_t buffer_size, esp_lcd_panel_handle_t *out);
/* The QSPI controllers board_io_panel.c names; the probe drives none, so the sim refuses them. */
typedef struct { struct { unsigned use_qspi_interface : 1; } flags; } axs15231b_vendor_config_t;
typedef struct { struct { unsigned use_qspi_interface : 1; } flags; } sh8601_vendor_config_t;
typedef struct { struct { unsigned use_qspi_interface : 1; } flags; } co5300_vendor_config_t;
esp_err_t esp_lcd_new_panel_axs15231b(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                      esp_lcd_panel_handle_t *out);
esp_err_t esp_lcd_new_panel_sh8601(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out);
esp_err_t esp_lcd_new_panel_co5300(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out);
esp_err_t esp_lcd_new_panel_st7735(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *out);

typedef struct {
    uint32_t pclk_hz, h_res, v_res;
    uint32_t hsync_pulse_width, hsync_back_porch, hsync_front_porch;
    uint32_t vsync_pulse_width, vsync_back_porch, vsync_front_porch;
    struct { uint32_t hsync_idle_low : 1, vsync_idle_low : 1, de_idle_high : 1,
             pclk_active_neg : 1, pclk_idle_high : 1; } flags;
} esp_lcd_rgb_timing_t;
typedef struct {
    lcd_clock_source_t clk_src;
    esp_lcd_rgb_timing_t timings;
    size_t data_width;
    uint32_t in_color_format, out_color_format;
    size_t num_fbs, bounce_buffer_size_px, dma_burst_size;
    int hsync_gpio_num, vsync_gpio_num, de_gpio_num, pclk_gpio_num, disp_gpio_num;
    int data_gpio_nums[16];
    struct { uint32_t disp_active_low : 1, refresh_on_demand : 1,
             fb_in_psram : 1, double_fb : 1, no_fb : 1,
             bb_invalidate_cache : 1; } flags;
} esp_lcd_rgb_panel_config_t;
esp_err_t esp_lcd_new_rgb_panel(const esp_lcd_rgb_panel_config_t *c,
                                esp_lcd_panel_handle_t *out);
/* board_io_rgb.c's vsync restart; only the components/board_io host test builds it. */
typedef struct { int unused; } esp_lcd_rgb_panel_event_data_t;
typedef struct { bool (*on_vsync)(esp_lcd_panel_handle_t panel, const esp_lcd_rgb_panel_event_data_t *event, void *context); } esp_lcd_rgb_panel_event_callbacks_t;
esp_err_t esp_lcd_rgb_panel_restart(esp_lcd_panel_handle_t panel);
esp_err_t esp_lcd_rgb_panel_register_event_callbacks(esp_lcd_panel_handle_t panel,
                                                     const esp_lcd_rgb_panel_event_callbacks_t *callbacks, void *context);

esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t p);
esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t p);
esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t p);
esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t p, int x0, int y0,
                                    int x1, int y1, const void *data);
esp_err_t esp_lcd_panel_swap_xy(esp_lcd_panel_handle_t p, bool swap);
esp_err_t esp_lcd_panel_mirror(esp_lcd_panel_handle_t p, bool mx, bool my);
esp_err_t esp_lcd_panel_set_gap(esp_lcd_panel_handle_t p, int x, int y);
esp_err_t esp_lcd_panel_invert_color(esp_lcd_panel_handle_t p, bool on);
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t p, bool on);

/* ---- touch ---------------------------------------------------------------- */
typedef struct sim_touch *esp_lcd_touch_handle_t;
typedef struct {
    uint16_t x_max, y_max;
    int rst_gpio_num, int_gpio_num;
    struct { unsigned reset : 1, interrupt : 1; } levels;
    struct { unsigned swap_xy : 1, mirror_x : 1, mirror_y : 1; } flags;
    void (*process_coordinates)(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength,
                                uint8_t *point_num, uint8_t max_point_num);
    void *user_data, *driver_data;
} esp_lcd_touch_config_t;
/* esp_lcd_touch's handle keeps its config as `config`; board_io reads it there. */
struct sim_touch { esp_lcd_touch_config_t config; bool pressed; int x, y; };
typedef struct { uint8_t dev_addr; } esp_lcd_touch_io_gt911_config_t;
typedef struct { uint16_t x, y, strength; uint8_t track_id; } esp_lcd_touch_point_data_t;
#define ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS 0x38
#define ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG() { .dev_addr = 0x38, \
    .control_phase_bytes = 1, .dc_bit_offset = 0, .lcd_cmd_bits = 8, \
    .flags = { .disable_control_phase = 1 } }
esp_err_t esp_lcd_touch_new_i2c_ft5x06(esp_lcd_panel_io_handle_t io,
                                       const esp_lcd_touch_config_t *c,
                                       esp_lcd_touch_handle_t *out);
/* board_io_touch.c names these; the probe opens only an FT5x06, so the sim refuses them. */
#define ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP 0x14
#define ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG() { .dev_addr = 0x5D, .control_phase_bytes = 1, \
    .lcd_cmd_bits = 16, .flags = { .disable_control_phase = 1 } }
#define ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG() { .dev_addr = 0x15, .control_phase_bytes = 1, \
    .lcd_cmd_bits = 8, .flags = { .disable_control_phase = 1 } }
esp_err_t esp_lcd_touch_new_i2c_gt911(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                      esp_lcd_touch_handle_t *out);
esp_err_t esp_lcd_touch_new_i2c_cst816s(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                        esp_lcd_touch_handle_t *out);
#define ESP_LCD_TOUCH_IO_I2C_CST328_CONFIG() { .dev_addr = 0x1A, .control_phase_bytes = 1, \
    .lcd_cmd_bits = 16, .flags = { .disable_control_phase = 1 } }
#define ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG() { .dev_addr = 0x3B, .control_phase_bytes = 1, \
    .lcd_cmd_bits = 8, .flags = { .disable_control_phase = 1 } }
esp_err_t esp_lcd_touch_new_i2c_cst328(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                       esp_lcd_touch_handle_t *out);
#define ESP_LCD_TOUCH_IO_I2C_ST7123_CONFIG() { .dev_addr = 0x55, .control_phase_bytes = 1, \
    .lcd_cmd_bits = 16, .flags = { .disable_control_phase = 1 } }
esp_err_t esp_lcd_touch_new_i2c_st7123(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                       esp_lcd_touch_handle_t *out);
esp_err_t esp_lcd_touch_new_i2c_axs15231b(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                          esp_lcd_touch_handle_t *out);
#define ESP_LCD_TOUCH_IO_I2C_TT21100_CONFIG() { .dev_addr = 0x24, .control_phase_bytes = 1, \
    .lcd_cmd_bits = 16, .flags = { .disable_control_phase = 1 } }
#define ESP_LCD_TOUCH_IO_I2C_GT1151_CONFIG() { .dev_addr = 0x14, .control_phase_bytes = 1, \
    .lcd_cmd_bits = 16, .flags = { .disable_control_phase = 1 } }
esp_err_t esp_lcd_touch_new_i2c_tt21100(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                        esp_lcd_touch_handle_t *out);
esp_err_t esp_lcd_touch_new_i2c_gt1151(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *c,
                                       esp_lcd_touch_handle_t *out);
esp_err_t esp_lcd_touch_del(esp_lcd_touch_handle_t t);
esp_err_t esp_lcd_touch_read_data(esp_lcd_touch_handle_t t);
esp_err_t esp_lcd_touch_get_data(esp_lcd_touch_handle_t t,
                                 esp_lcd_touch_point_data_t *pts, uint8_t *cnt,
                                 uint8_t max);

/* ---- temperature sensor (pinchar.c is not built; declared for completeness) */
