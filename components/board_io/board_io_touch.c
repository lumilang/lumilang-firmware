/* @req HW-64 @req HW-32 @req HW-66. GT911, FT5x06, CST816, CST328, AXS15231B, CHSC6x, TT21100 and GT1151 through
 * esp_lcd_touch; logged under the display's tag. */
#include "board_io_touch.h"

#include "esp_lcd_axs15231b.h"
#include "esp_lcd_touch_cst328.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_touch_gt1151.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lcd_touch_st7123.h"
#include "esp_lcd_touch_tt21100.h"
#include "esp_log.h"

static const char *TAG = "disp";

/* @req HW-32. A CST816 sleeps a few seconds after its last touch and NACKs until touched;
 * register 0xFE (DisAutoSleep, CST816S datasheet) set non-zero keeps it answering. */
static void cst816_stay_awake(esp_lcd_panel_io_handle_t io)
{
    const uint8_t on = 1;
    if (esp_lcd_panel_io_tx_param(io, 0xFE, &on, 1) != ESP_OK) {
        ESP_LOGW(TAG, "CST816 refused DisAutoSleep - taps after an idle spell may be missed");
    }
}

static esp_lcd_panel_io_i2c_config_t io_config_for(board_io_touch_kind_t kind)
{
    switch (kind) {
        case BOARD_IO_TOUCH_GT911:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
        case BOARD_IO_TOUCH_CST816:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
        case BOARD_IO_TOUCH_CST328:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_CST328_CONFIG();
        case BOARD_IO_TOUCH_AXS15231B:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG();
        case BOARD_IO_TOUCH_ST7123:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_ST7123_CONFIG();
        case BOARD_IO_TOUCH_TT21100:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_TT21100_CONFIG();
        case BOARD_IO_TOUCH_GT1151:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_GT1151_CONFIG();
        case BOARD_IO_TOUCH_CHSC6X: {
            /* The FT5x06's framing (one register byte, no control phase) at the CHSC6x's address. */
            esp_lcd_panel_io_i2c_config_t chsc6x = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
            chsc6x.dev_addr = BOARD_IO_CHSC6X_ADDRESS;
            return chsc6x;
        }
        default:
            return (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    }
}

static board_io_touch_create_t creator_for(board_io_touch_kind_t kind)
{
    switch (kind) {
        case BOARD_IO_TOUCH_GT911:     return esp_lcd_touch_new_i2c_gt911;
        case BOARD_IO_TOUCH_CST816:    return esp_lcd_touch_new_i2c_cst816s;
        case BOARD_IO_TOUCH_CST328:    return esp_lcd_touch_new_i2c_cst328;
        case BOARD_IO_TOUCH_AXS15231B: return esp_lcd_touch_new_i2c_axs15231b;
        case BOARD_IO_TOUCH_CHSC6X:    return board_io_touch_new_chsc6x;
        case BOARD_IO_TOUCH_ST7123:    return esp_lcd_touch_new_i2c_st7123;
        case BOARD_IO_TOUCH_TT21100:   return esp_lcd_touch_new_i2c_tt21100;
        case BOARD_IO_TOUCH_GT1151:    return esp_lcd_touch_new_i2c_gt1151;
        default:                       return esp_lcd_touch_new_i2c_ft5x06;
    }
}

/* @req HW-64. The GT911's stored output range, against the frame the panel expects: taps scaled when
 * the two differ, logged either way, never silently off-scale. One touch controller per image. */
static int s_gt911_x, s_gt911_y;

static void gt911_scale(esp_lcd_touch_handle_t touch, uint16_t *x, uint16_t *y, uint16_t *strength, uint8_t *count,
                        uint8_t max)
{
    (void) strength;
    (void) max;
    for (int point = 0; point < *count; point++) {   /* before esp_lcd_touch mirrors and swaps: the controller's frame */
        x[point] = board_io_touch_scale(x[point], s_gt911_x, touch->config.x_max);
        y[point] = board_io_touch_scale(y[point], s_gt911_y, touch->config.y_max);
    }
}

static void gt911_check_range(esp_lcd_panel_io_handle_t io, esp_lcd_touch_handle_t touch)
{
    uint8_t stored[4];
    if (esp_lcd_panel_io_rx_param(io, 0x8048, stored, sizeof stored) != ESP_OK) {
        ESP_LOGW(TAG, "GT911: output range (0x8048) unreadable - taps are taken as %ux%u unchecked",
                 touch->config.x_max, touch->config.y_max);
        return;
    }
    switch (board_io_gt911_range(stored, touch->config.x_max, touch->config.y_max, &s_gt911_x, &s_gt911_y)) {
    case BOARD_IO_RANGE_SAME:
        ESP_LOGI(TAG, "GT911: output range %dx%d matches the glass", s_gt911_x, s_gt911_y);
        break;
    case BOARD_IO_RANGE_SCALE:
        touch->config.process_coordinates = gt911_scale;
        ESP_LOGW(TAG, "GT911: output range %dx%d, glass %ux%u - every tap is scaled", s_gt911_x, s_gt911_y,
                 touch->config.x_max, touch->config.y_max);
        break;
    case BOARD_IO_RANGE_UNUSABLE:
        ESP_LOGE(TAG, "GT911: output range %dx%d is no range - taps are taken as %ux%u unscaled", s_gt911_x,
                 s_gt911_y, touch->config.x_max, touch->config.y_max);
        break;
    }
}

esp_err_t board_io_touch_attach(i2c_master_bus_handle_t bus, esp_lcd_panel_io_i2c_config_t io_config,
                                board_io_touch_create_t create, const board_io_touch_t *config,
                                esp_lcd_touch_handle_t *touch, esp_lcd_panel_io_handle_t *io)
{
    io_config.dev_addr = config->address ? config->address : io_config.dev_addr;
    io_config.scl_speed_hz = config->clock_hz ? config->clock_hz : io_config.scl_speed_hz;
    if (config->timeout_ms) {
        io_config.transaction_timeout_ms = config->timeout_ms;
    }
    esp_lcd_panel_io_handle_t touch_io = NULL;
    if (esp_lcd_new_panel_io_i2c(bus, &io_config, &touch_io) != ESP_OK) {
        return ESP_FAIL;
    }
    esp_lcd_touch_config_t touch_config = {
        .x_max = (uint16_t) config->x_max,
        .y_max = (uint16_t) config->y_max,
        .rst_gpio_num = config->reset_gpio,
        .int_gpio_num = config->interrupt_gpio,
        .flags = {.swap_xy = config->swap_xy, .mirror_x = config->mirror_x, .mirror_y = config->mirror_y},
        .driver_data = config->driver_data,
    };
    esp_err_t error = create(touch_io, &touch_config, touch);
    if (error != ESP_OK) {
        esp_lcd_panel_io_del(touch_io);
        touch_io = NULL;
    }
    if (io) {
        *io = touch_io;
    }
    return error;
}

esp_err_t board_io_touch_try(i2c_master_bus_handle_t bus, board_io_touch_kind_t kind, const board_io_touch_t *config,
                             esp_lcd_touch_handle_t *touch, esp_lcd_panel_io_handle_t *io)
{
    esp_lcd_panel_io_i2c_config_t io_config = io_config_for(kind);
    /* @req HW-64. With a reset and an INT pin the GT911 driver holds INT for this address while reset rises. */
    esp_lcd_touch_io_gt911_config_t gt911 = {.dev_addr = (uint8_t) (config->address ? config->address : io_config.dev_addr)};
    board_io_touch_t with = *config;
    with.driver_data = kind == BOARD_IO_TOUCH_GT911 ? &gt911 : NULL;
    esp_lcd_panel_io_handle_t touch_io = NULL;
    esp_err_t error = board_io_touch_attach(bus, io_config, creator_for(kind), &with, touch, &touch_io);
    if (error == ESP_OK && kind == BOARD_IO_TOUCH_CST816) {
        cst816_stay_awake(touch_io);
    }
    if (error == ESP_OK && kind == BOARD_IO_TOUCH_GT911) {
        gt911_check_range(touch_io, *touch);
    }
    if (io) {
        *io = touch_io;
    }
    return error;
}

board_io_touch_kind_t board_io_touch_open_any(i2c_master_bus_handle_t bus, board_io_touch_kind_t named,
                                              const board_io_touch_t *config, uint32_t gt911_hz,
                                              esp_lcd_touch_handle_t *touch)
{
    board_io_touch_try_t tries[BOARD_IO_TOUCH_TRIES];
    board_io_touch_tries(named, config->address, tries);
    for (size_t attempt = 0; attempt < BOARD_IO_TOUCH_TRIES; attempt++) {
        board_io_touch_t one = *config;
        one.address = tries[attempt].address;
        uint16_t address = one.address ? one.address : (uint16_t) io_config_for(tries[attempt].kind).dev_addr;
        if (config->avoid_address && address == config->avoid_address) {   /* a write there drives another part */
            ESP_LOGW(TAG, "%s not tried: 0x%02x belongs to another part on this bus",
                     board_io_touch_name(tries[attempt].kind), address);
            continue;
        }
        one.clock_hz = tries[attempt].kind == BOARD_IO_TOUCH_GT911 ? gt911_hz : 0;
        /* @req HW-64. INT only beside a reset it can latch an address for; neither again after the first. */
        one.reset_gpio = tries[attempt].reset ? config->reset_gpio : -1;
        one.interrupt_gpio = one.reset_gpio >= 0 ? config->interrupt_gpio : -1;
        if (board_io_touch_try(bus, tries[attempt].kind, &one, touch, NULL) == ESP_OK) {
            return tries[attempt].kind;
        }
        if (tries[attempt].address) {
            ESP_LOGW(TAG, "%s at 0x%02x did not answer", board_io_touch_name(tries[attempt].kind), tries[attempt].address);
        } else {
            ESP_LOGW(TAG, "%s at its default address did not answer", board_io_touch_name(tries[attempt].kind));
        }
    }
    return BOARD_IO_TOUCH_UNKNOWN;
}
