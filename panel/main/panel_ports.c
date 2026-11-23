/* The board's plugin buses and ports (board_ports.h), served to cap_i2c and cap_uart. @req HW-58 */
#include "panel_ports.h"

#if __has_include("driver/i2c_master.h")   /* empty off ESP-IDF, as panel_display.c is (HW-40) */

#include <stdio.h>
#include <string.h>

#include "board_ports.h"
#include "esp_log.h"
#include "board_io_i2c.h"

static const char *TAG = "ports";
static char s_board[32];
static uint8_t s_failed;           /* a bit per I2C index whose bus could not be opened; said once, never retried */

static const board_port_t *row(char kind, uint8_t index)
{
    for (const board_port_t *port = BOARD_PORTS; s_board[0] && port->board; port++) {
        if (port->kind == kind && port->index == index && !strcmp(port->board, s_board)) return port;
    }
    return NULL;
}

void panel_ports_start(const char *board)
{
    snprintf(s_board, sizeof s_board, "%s", board ? board : "");
    for (uint8_t index = 0; index < 4; index++) {   /* two I2C buses, up to four UARTs (HW-58) */
        const board_port_t *i2c = row('i', index), *uart = row('u', index);
        if (i2c) ESP_LOGI(TAG, "plugin I2C bus %u: sda %d scl %d", index, i2c->sda_or_tx, i2c->scl_or_rx);
        if (uart) {
            ESP_LOGI(TAG, "plugin UART %u: tx %d rx %d on UART_NUM_%u", index, uart->sda_or_tx, uart->scl_or_rx, index + 1u);
        }
    }
}

int panel_ports_count(char kind)
{
    int count = 0;
    while (row(kind, (uint8_t) count)) count++;
    return count;
}

void *panel_ports_i2c_bus(uint8_t index)
{
    const board_port_t *port = row('i', index);
    if (!port || index >= 8 || (s_failed & 1u << index)) return NULL;
    void *bus = board_io_i2c_lease(port->sda_or_tx, port->scl_or_rx, BOARD_IO_I2C_UNFILTERED);
    if (!bus) {
        s_failed |= (uint8_t) (1u << index);
        ESP_LOGW(TAG, "plugin I2C bus %u: no I2C port left on this chip", index);
    }
    return bus;
}

bool panel_ports_i2c_reserved(uint8_t index, uint8_t address)
{
    const board_port_t *port = row('i', index);
    return !port || memchr(port->reserved, address, port->reserved_count) != NULL;
}

bool panel_ports_uart_pins(uint8_t index, int *tx, int *rx)
{
    const board_port_t *port = row('u', index);
    if (!port) return false;
    *tx = port->sda_or_tx;
    *rx = port->scl_or_rx;
    return true;
}
#endif
