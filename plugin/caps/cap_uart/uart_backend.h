#pragma once
/* Where the ports are. The device's port n is UART_NUM_1 + n on the board's exposed pins (uart_backend_esp.c); a host
 * test supplies a mock. @req PLG-105 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_uart.h"

typedef struct {
    bool (*port_exposed)(uint8_t port);
    int32_t (*open)(uint8_t port, const cap_uart_format_t *format, size_t rx_ring);   /* 0 or CAP_UART_ERR_IO */
    int32_t (*write)(uint8_t port, const uint8_t *data, size_t length, uint32_t timeout_ms);
    int32_t (*read)(uint8_t port, uint8_t *data, size_t room, uint32_t timeout_ms);
    int32_t (*available)(uint8_t port);
    uint32_t (*dropped)(uint8_t port);   /* since its open */
    void (*close)(uint8_t port);
    void (*lock)(void);                  /* around the handle table only; NULL where one task calls */
    void (*unlock)(void);
} cap_uart_backend_t;

const cap_uart_backend_t *cap_uart_platform(void);
