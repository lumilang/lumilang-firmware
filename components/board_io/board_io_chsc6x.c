/* @req HW-66. The CHSC6x touch controller (Seeed's XIAO round display) as an esp_lcd_touch driver.
 * No registry driver exists in C; the frame is espp/chsc6x's (MIT): five bytes from register 0,
 * byte 0 non-zero while touched, x in byte 2, y in byte 4. One point; there is no ID register. */
#include <stdlib.h>
#include <string.h>

#include "board_io_touch.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "chsc6x";

#define FRAME_BYTES 5

static esp_err_t chsc6x_read_data(esp_lcd_touch_handle_t touch)
{
    uint8_t frame[FRAME_BYTES] = {0};
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_rx_param(touch->io, 0x00, frame, sizeof frame), TAG, "frame read");
    portENTER_CRITICAL(&touch->data.lock);
    touch->data.points = frame[0] ? 1 : 0;
    touch->data.coords[0].x = frame[2];
    touch->data.coords[0].y = frame[4];
    touch->data.coords[0].strength = 0;
    portEXIT_CRITICAL(&touch->data.lock);
    return ESP_OK;
}

static bool chsc6x_get_xy(esp_lcd_touch_handle_t touch, uint16_t *x, uint16_t *y, uint16_t *strength,
                          uint8_t *point_count, uint8_t max_points)
{
    portENTER_CRITICAL(&touch->data.lock);
    *point_count = touch->data.points > max_points ? max_points : touch->data.points;
    if (*point_count) {
        x[0] = touch->data.coords[0].x;
        y[0] = touch->data.coords[0].y;
        if (strength) {
            strength[0] = 0;
        }
    }
    touch->data.points = 0;
    portEXIT_CRITICAL(&touch->data.lock);
    return *point_count > 0;
}

static esp_err_t chsc6x_delete(esp_lcd_touch_handle_t touch)
{
    if (touch->config.rst_gpio_num >= 0) {
        gpio_reset_pin(touch->config.rst_gpio_num);
    }
    free(touch);
    return ESP_OK;
}

esp_err_t board_io_touch_new_chsc6x(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                    esp_lcd_touch_handle_t *out)
{
    esp_lcd_touch_handle_t touch = calloc(1, sizeof(esp_lcd_touch_t));
    ESP_RETURN_ON_FALSE(touch, ESP_ERR_NO_MEM, TAG, "no memory for the handle");
    touch->io = io;
    touch->read_data = chsc6x_read_data;
    touch->get_xy = chsc6x_get_xy;
    touch->del = chsc6x_delete;
    touch->data.lock.owner = portMUX_FREE_VAL;
    memcpy(&touch->config, config, sizeof touch->config);
    if (config->rst_gpio_num >= 0) {
        gpio_config_t reset = {.mode = GPIO_MODE_OUTPUT, .pin_bit_mask = 1ULL << config->rst_gpio_num};
        gpio_config(&reset);
        gpio_set_level(config->rst_gpio_num, config->levels.reset);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(config->rst_gpio_num, !config->levels.reset);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    /* Answering a frame read is the only sign of life this part gives. */
    esp_err_t error = chsc6x_read_data(touch);
    if (error != ESP_OK) {
        chsc6x_delete(touch);
        return error;
    }
    touch->data.points = 0;
    *out = touch;
    return ESP_OK;
}
