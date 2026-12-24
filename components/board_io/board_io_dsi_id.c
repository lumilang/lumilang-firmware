/* @req HW-90. The panel ID read over the DSI command channel, each step bounded in time: a glass that never turns the bus
 * around would leave ESP-IDF's own read waiting on a flag no timeout sets. Built only with CONFIG_BOARD_IO_DSI_PANEL_ID.
 * The bounded read follows Waveshare's lcd_panel_probe.c (waveshare/waveshare_boards 0.3.9, Apache-2.0). */
#include "board_io_display.h"

#if SOC_MIPI_DSI_SUPPORTED
#include <string.h>

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_host_ll.h"
#include "hal/mipi_dsi_types.h"

enum { STEP_TIMEOUT_US = 100000 };

static bool header_sent(dsi_host_dev_t *host, mipi_dsi_data_type_t type, uint8_t high, uint8_t low, int64_t deadline_us)
{
    while (mipi_dsi_host_ll_gen_is_cmd_fifo_full(host)) {
        if (esp_timer_get_time() >= deadline_us) {
            return false;
        }
        vTaskDelay(1);
    }
    mipi_dsi_host_ll_gen_set_packet_header(host, 0, type, high, low);
    return true;
}

static bool id_write(void *unused, uint8_t command, uint8_t value)
{
    (void) unused;
    return header_sent(MIPI_DSI_LL_GET_HOST(0), MIPI_DSI_DT_DCS_SHORT_WRITE_1, value, command,
                       esp_timer_get_time() + STEP_TIMEOUT_US);
}

static bool id_read(void *unused, uint8_t command, uint8_t *bytes, int length)
{
    (void) unused;
    dsi_host_dev_t *host = MIPI_DSI_LL_GET_HOST(0);
    int64_t deadline_us = esp_timer_get_time() + STEP_TIMEOUT_US;
    memset(bytes, 0, (size_t) length);
    while (!mipi_dsi_host_ll_gen_is_read_fifo_empty(host)) {   /* what an earlier read left */
        (void) mipi_dsi_host_ll_gen_read_payload_fifo(host);
        if (esp_timer_get_time() >= deadline_us) {
            return false;
        }
    }
    if (!header_sent(host, MIPI_DSI_DT_SET_MAXIMUM_RETURN_PKT, 0, (uint8_t) length, deadline_us)) {
        return false;
    }
    mipi_dsi_host_ll_enable_video_mode(host, false);
    mipi_dsi_host_ll_enable_bta(host, true);
    mipi_dsi_host_ll_gen_set_rx_vcid(host, 0);
    bool answered = header_sent(host, MIPI_DSI_DT_DCS_READ_0, 0, command, deadline_us);
    while (answered && (mipi_dsi_host_ll_gen_is_read_cmd_busy(host) || mipi_dsi_host_ll_gen_is_read_fifo_empty(host))) {
        answered = esp_timer_get_time() < deadline_us;
        vTaskDelay(1);
    }
    int copied = 0;
    while (answered && !mipi_dsi_host_ll_gen_is_read_fifo_empty(host)) {
        uint32_t word = mipi_dsi_host_ll_gen_read_payload_fifo(host);
        for (int shift = 0; shift < 32 && copied < length; shift += 8) {
            bytes[copied++] = (uint8_t) (word >> shift);
        }
    }
    mipi_dsi_host_ll_enable_bta(host, false);
    return answered && copied == length;
}

const board_io_panel_id_t *board_io_dsi_identify(const board_io_panel_ids_t *table, int reset_gpio, bool *bus_failed)
{
    /* The ID reads back only after a hardware reset; the driver resets the glass again before its init. */
    if (reset_gpio >= 0) {
        gpio_config_t reset = {.pin_bit_mask = 1ULL << reset_gpio, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&reset);
        gpio_set_level(reset_gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(5));
        gpio_set_level(reset_gpio, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(reset_gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    board_io_panel_id_bus_t bus = {.write = id_write, .read = id_read, .context = NULL};
    return board_io_panel_id_pick(table, &bus, bus_failed);
}
#endif
