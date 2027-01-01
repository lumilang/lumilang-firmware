#pragma once
/* @req DEV-54
 * The receive interrupt's callback, from components/esp_driver_uart/include/driver/uart_select.h: a feed calls it. */
#include "driver/uart.h"

typedef enum { UART_SELECT_READ_NOTIF, UART_SELECT_WRITE_NOTIF, UART_SELECT_ERROR_NOTIF } uart_select_notif_t;
typedef void (*uart_select_notif_callback_t)(uart_port_t uart_num, uart_select_notif_t what, BaseType_t *task_woken);

void uart_set_select_notif_callback(uart_port_t uart_num, uart_select_notif_callback_t callback);
