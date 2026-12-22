/* @req HW-215. The co-processor link's UART: 8N1, no flow control, a reader task feeding board_io_coprocessor_feed(). */
#include "board_io_coprocessor.h"
#include "board_io_uart_port.h"

#include <stdlib.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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
    const board_io_uart_wiring_t wiring = {.port = pins->port, .tx = pins->tx, .rx = pins->rx, .rts = -1, .cts = -1, .baud = pins->baud};
    if (!deliver || !board_io_uart_port_open(TAG, &wiring, RECEIVE_BUFFER_BYTES)) {
        return NULL;
    }
    board_io_coprocessor_t *link = calloc(1, sizeof *link);
    if (link) {
        *link = (board_io_coprocessor_t){.port = pins->port, .deliver = deliver, .context = context};
        if (xTaskCreate(reader_task, "coprocessor", READER_STACK_BYTES, link, 5, NULL) != pdPASS) {
            free(link);
            link = NULL;
        }
    }
    if (!link) {
        ESP_LOGE(TAG, "UART%d: no memory for the link's reader", pins->port);
        uart_driver_delete(pins->port);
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
