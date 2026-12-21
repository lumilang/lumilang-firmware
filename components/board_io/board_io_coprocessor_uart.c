/* @req HW-215. The co-processor link's UART: 8N1, no flow control, a reader task feeding board_io_coprocessor_feed(). */
#include "board_io_coprocessor.h"

#include <stdlib.h>

#include "driver/uart.h"
#include "soc/soc_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "coprocessor";

#define READER_STACK_BYTES 3072
#define RECEIVE_BUFFER_BYTES 256

struct board_io_coprocessor {
    int port;
    board_io_coprocessor_reader_t reader;
    board_io_coprocessor_deliver_t deliver;
    void *context;
};

static void reader_task(void *argument)
{
    board_io_coprocessor_t *link = argument;
    uint8_t bytes[64];
    for (;;) {
        int count = uart_read_bytes(link->port, bytes, sizeof bytes, pdMS_TO_TICKS(100));
        if (count > 0) {
            board_io_coprocessor_feed(&link->reader, bytes, (size_t)count, link->deliver, link->context);
        }
    }
}

board_io_coprocessor_t *board_io_coprocessor_open(const board_io_coprocessor_pins_t *pins,
                                                  board_io_coprocessor_deliver_t deliver, void *context)
{
#if CONFIG_ESP_CONSOLE_UART
    if (pins->port == CONFIG_ESP_CONSOLE_UART_NUM) {
        ESP_LOGE(TAG, "UART%d is the console", pins->port);
        return NULL;
    }
#endif
    if (pins->port < 0 || pins->port >= SOC_UART_HP_NUM || !deliver) {
        ESP_LOGE(TAG, "UART%d is not a port this chip has", pins->port);
        return NULL;
    }
    const uart_config_t config = {
        .baud_rate = pins->baud, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_is_driver_installed(pins->port)) {
        ESP_LOGE(TAG, "UART%d is already in use", pins->port);
        return NULL;
    }
    esp_err_t result = uart_driver_install(pins->port, RECEIVE_BUFFER_BYTES, 0, 0, NULL, 0);
    bool installed = result == ESP_OK;
    if (installed && (result = uart_param_config(pins->port, &config)) == ESP_OK) {
        result = uart_set_pin(pins->port, pins->tx, pins->rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    board_io_coprocessor_t *link = result == ESP_OK ? calloc(1, sizeof *link) : NULL;
    if (link) {
        *link = (board_io_coprocessor_t){.port = pins->port, .deliver = deliver, .context = context};
        if (xTaskCreate(reader_task, "coprocessor", READER_STACK_BYTES, link, 5, NULL) != pdPASS) {
            free(link);
            link = NULL;
        }
    }
    if (!link) {
        ESP_LOGE(TAG, "UART%d tx %d rx %d at %d baud did not open: %s", pins->port, pins->tx, pins->rx, pins->baud,
                 esp_err_to_name(result == ESP_OK ? ESP_ERR_NO_MEM : result));
        if (installed) {
            uart_driver_delete(pins->port);
        }
        return NULL;
    }
    board_io_coprocessor_send(link, BOARD_IO_COPROCESSOR_POWER_ON, NULL, 0);
    return link;
}

bool board_io_coprocessor_send(board_io_coprocessor_t *link, uint8_t type, const void *payload, size_t payload_length)
{
    uint8_t frame[BOARD_IO_COPROCESSOR_FRAME_MAX];
    size_t length = board_io_coprocessor_command(type, payload, payload_length, frame, sizeof frame);
    return length && uart_write_bytes(link->port, frame, length) == (int)length;
}

uint32_t board_io_coprocessor_dropped(const board_io_coprocessor_t *link)
{
    return link->reader.dropped;
}
