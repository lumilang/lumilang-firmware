/* cap_uart on the panel: UART_NUM_1 on the pins the board file exposes (panel_ports.c, HW-58). UART_NUM_0 is the
 * panel's console and setup line, so it is never opened here. The driver's ISR fills its RX ring, so nothing waits
 * on a byte; a FIFO overflow arrives as an event and is counted. @req PLG-105 @req HW-58 */
#include <stdbool.h>

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "cap_uart.h"
#include "uart_backend.h"

#define PLUGIN_UART UART_NUM_1
#define EVENTS 16   /* drained on every call; at 115200 baud a 33 ms tick leaves about 4 */

/* The panel's (panel/main/panel_ports.c); weak so an image without a board layer exposes nothing. */
__attribute__((weak)) bool panel_ports_uart_pins(uint8_t index, int *tx, int *rx)
{
    (void) index;
    (void) tx;
    (void) rx;
    return false;
}

static portMUX_TYPE s_table_lock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_driver_storage;
static SemaphoreHandle_t s_driver;   /* a close on one task must not delete the driver under a read on another */
static QueueHandle_t s_events;
static uint32_t s_dropped;

static void hold(void)
{
    if (!s_driver) s_driver = xSemaphoreCreateMutexStatic(&s_driver_storage);   /* first open; ports are claimed one at a time */
    xSemaphoreTake(s_driver, portMAX_DELAY);
}

static void let_go(void) { xSemaphoreGive(s_driver); }

static bool port_exposed(uint8_t port)
{
    int tx, rx;
    return panel_ports_uart_pins(port, &tx, &rx);
}

static int32_t open_port(uint8_t port, const cap_uart_format_t *format, size_t rx_ring)
{
    int tx, rx;
    const uart_config_t config = {
        .baud_rate = (int) format->baud,
        .data_bits = (uart_word_length_t) (format->data_bits - 5),   /* UART_DATA_5_BITS is 0 */
        .parity = format->parity == 'E' ? UART_PARITY_EVEN : format->parity == 'O' ? UART_PARITY_ODD : UART_PARITY_DISABLE,
        .stop_bits = format->stop_bits == 2 ? UART_STOP_BITS_2 : UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    int32_t result = CAP_UART_ERR_IO;
    hold();
    if (panel_ports_uart_pins(port, &tx, &rx) &&
        uart_driver_install(PLUGIN_UART, (int) rx_ring, 0, EVENTS, &s_events, 0) == ESP_OK) {
        if (uart_param_config(PLUGIN_UART, &config) == ESP_OK &&
            uart_set_pin(PLUGIN_UART, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK) {
            s_dropped = 0;
            result = 0;
        } else {
            uart_driver_delete(PLUGIN_UART);
            s_events = NULL;
        }
    }
    let_go();
    return result;
}

/* An overflow event, or a queue found full, since one behind it may have been dropped: over-counted, never missed.
 * @cost O(EVENTS) per call */
static void drain_events(void)
{
    uart_event_t event;
    if (s_events && uxQueueMessagesWaiting(s_events) == EVENTS) s_dropped++;
    while (s_events && xQueueReceive(s_events, &event, 0) == pdTRUE) {
        if (event.type == UART_FIFO_OVF) s_dropped++;   /* a full ring stalls the FIFO; bytes go when it overflows */
    }
}

static int32_t write_port(uint8_t port, const uint8_t *data, size_t length, uint32_t timeout_ms)
{
    (void) port;
    size_t sent = 0;
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    hold();
    for (;;) {
        int taken = uart_tx_chars(PLUGIN_UART, (const char *) data + sent, (uint32_t) (length - sent));
        if (taken > 0) sent += (size_t) taken;
        if (taken < 0 || sent == length || (int32_t) (until - xTaskGetTickCount()) <= 0) {
            let_go();
            return taken < 0 ? CAP_UART_ERR_IO : (int32_t) sent;
        }
        vTaskDelay(1);
    }
}

static int32_t read_port(uint8_t port, uint8_t *data, size_t room, uint32_t timeout_ms)
{
    (void) port;
    hold();
    drain_events();
    int got = uart_read_bytes(PLUGIN_UART, data, (uint32_t) room, pdMS_TO_TICKS(timeout_ms));
    let_go();
    return got < 0 ? CAP_UART_ERR_IO : got;
}

static int32_t available(uint8_t port)
{
    (void) port;
    size_t buffered = 0;
    hold();
    drain_events();
    esp_err_t result = uart_get_buffered_data_len(PLUGIN_UART, &buffered);
    let_go();
    return result == ESP_OK ? (int32_t) buffered : CAP_UART_ERR_IO;
}

static uint32_t dropped(uint8_t port)
{
    (void) port;
    hold();
    drain_events();
    uint32_t count = s_dropped;
    let_go();
    return count;
}

static void close_port(uint8_t port)
{
    (void) port;
    hold();
    uart_driver_delete(PLUGIN_UART);
    s_events = NULL;
    let_go();
}

static void lock(void) { portENTER_CRITICAL(&s_table_lock); }

static void unlock(void) { portEXIT_CRITICAL(&s_table_lock); }

const cap_uart_backend_t *cap_uart_platform(void)
{
    static const cap_uart_backend_t backend = {port_exposed, open_port, write_port, read_port, available, dropped,
                                               close_port, lock, unlock};
    return &backend;
}
