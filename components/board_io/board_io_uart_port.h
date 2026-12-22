/* @req HW-215 @req HW-273. One UART opener for board_io's co-processor links (board_io_uart_port.c). */
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int port;                  /* UART number; never the console's */
    int tx, rx, rts, cts;      /* GPIOs, this chip's side; rts and cts -1 for none */
    int baud;
} board_io_uart_wiring_t;

/* Installs the driver with `receive_bytes` of buffer at 8N1 and `baud`, no flow control, on the wiring's pins. False, logged
 * under `tag`, when the port is the console's, not this chip's or already taken (never taken over), or a call fails. */
bool board_io_uart_port_open(const char *tag, const board_io_uart_wiring_t *wiring, size_t receive_bytes);
