#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * The console WEB-3's configuration arrives on.
 *
 * Copied from components/esp_driver_uart/include/driver/uart.h, reduced to
 * the two calls panel_setup.c makes. There is no UART; a scenario pushes
 * bytes into the double and panel_setup.c's own line assembler and parser
 * read them exactly as they read the real one - which is the point, because
 * the parser is the part WEB-3 says must refuse a configuration addressed to
 * a different board, and it is the part that can be got wrong.
 */
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

typedef enum { UART_NUM_0 = 0, UART_NUM_1 = 1 } uart_port_t;

esp_err_t uart_driver_install(uart_port_t uart_num, int rx_buffer_size,
                              int tx_buffer_size, int queue_size,
                              void *uart_queue, int intr_alloc_flags);
int       uart_read_bytes(uart_port_t uart_num, void *buf, uint32_t length,
                          TickType_t ticks_to_wait);
