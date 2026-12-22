/* @req HW-273. The esp-at modem's UART: 8N1 at the start rate, then the fast rate with RTS/CTS; one command at a time. */
#include "board_io_at_modem.h"
#include "board_io_uart_port.h"

#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "at_modem";

#define RECEIVE_BUFFER_BYTES 1024
#define FLOW_STOP_THRESHOLD_BYTES 100   /* RTS rises at 100 of the 128-byte hardware receive FIFO */
#define START_WAIT_MS 3000
#define COMMAND_WAIT_MS 2000
#define JOIN_WAIT_MS 20000
#define SCAN_WAIT_MS 10000

struct board_io_at_modem {
    board_io_at_modem_pins_t pins;
    board_io_at_reader_t reader;
};

/* The command loop's state: the end line it waits for and the caller's sink for the rest. */
typedef struct {
    board_io_at_line_t end;
    board_io_at_deliver_t deliver;
    void *context;
} exchange_t;

static void collect(void *argument, const char *line, board_io_at_line_t kind)
{
    exchange_t *exchange = argument;
    if (exchange->end != BOARD_IO_AT_OTHER) {
        return;
    }
    if (kind == BOARD_IO_AT_OK || kind == BOARD_IO_AT_ERROR || kind == BOARD_IO_AT_FAIL) {
        exchange->end = kind;
    } else if (exchange->deliver) {
        exchange->deliver(exchange->context, line, kind);
    }
}

board_io_at_line_t board_io_at_modem_command(board_io_at_modem_t *modem, const char *command, int timeout_ms,
                                             board_io_at_deliver_t deliver, void *context)
{
    exchange_t exchange = {.end = BOARD_IO_AT_OTHER, .deliver = deliver, .context = context};
    uart_flush_input(modem->pins.port);
    modem->reader.filled = 0;
    modem->reader.overlong = false;
    size_t length = strlen(command);
    if (uart_write_bytes(modem->pins.port, command, length) != (int)length) {
        return BOARD_IO_AT_OTHER;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    uint8_t bytes[64];
    while (exchange.end == BOARD_IO_AT_OTHER && esp_timer_get_time() < deadline) {
        int count = uart_read_bytes(modem->pins.port, bytes, sizeof bytes, pdMS_TO_TICKS(50));
        if (count > 0) {
            board_io_at_feed(&modem->reader, bytes, (size_t)count, collect, &exchange);
        }
    }
    if (exchange.end == BOARD_IO_AT_OTHER) {
        /* The command's name only: a join line carries the Wi-Fi password. */
        ESP_LOGD(TAG, "no answer to %.*s in %d ms", (int)strcspn(command, "=?\r"), command, timeout_ms);
    }
    return exchange.end;
}

/* AT until OK: esp-at prints "ready" once it runs, and the first command after a restart may meet "busy". */
static bool answers(board_io_at_modem_t *modem, int wait_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    while (esp_timer_get_time() < deadline) {
        if (board_io_at_modem_command(modem, "AT\r\n", 200, NULL, NULL) == BOARD_IO_AT_OK) {
            return true;
        }
    }
    return false;
}

static bool open_port(const board_io_at_modem_pins_t *pins)
{
    const board_io_uart_wiring_t wiring = {.port = pins->port, .tx = pins->tx, .rx = pins->rx, .rts = pins->rts, .cts = pins->cts,
                                           .baud = pins->baud};
    if (!board_io_uart_port_open(TAG, &wiring, RECEIVE_BUFFER_BYTES)) {
        return false;
    }
    /* Flow control is off at the start rate: hold RTS active so a modem that already uses it may send. */
    if (pins->rts >= 0 && uart_set_rts(pins->port, 1) != ESP_OK) {
        uart_driver_delete(pins->port);
        return false;
    }
    return true;
}

/* AT+UART_CUR answers OK at the old rate, then both sides move. */
static bool speed_up(board_io_at_modem_t *modem)
{
    const board_io_at_modem_pins_t *pins = &modem->pins;
    char command[48];
    if (!pins->fast_baud || pins->fast_baud == pins->baud) {
        return true;
    }
    if (pins->rts < 0 || pins->cts < 0 || !board_io_at_baud_command(pins->fast_baud, command, sizeof command) ||
        board_io_at_modem_command(modem, command, COMMAND_WAIT_MS, NULL, NULL) != BOARD_IO_AT_OK) {
        ESP_LOGE(TAG, "the modem did not take %d baud with RTS/CTS", pins->fast_baud);
        return false;
    }
    uart_wait_tx_done(pins->port, pdMS_TO_TICKS(100));
    if (uart_set_baudrate(pins->port, pins->fast_baud) != ESP_OK ||
        uart_set_hw_flow_ctrl(pins->port, UART_HW_FLOWCTRL_CTS_RTS, FLOW_STOP_THRESHOLD_BYTES) != ESP_OK) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    return answers(modem, 500);
}

board_io_at_modem_t *board_io_at_modem_open(const board_io_at_modem_pins_t *pins)
{
    board_io_at_modem_t *modem = calloc(1, sizeof *modem);
    if (!modem || !open_port(pins)) {
        free(modem);
        return NULL;
    }
    modem->pins = *pins;
    if (pins->enable) {
        pins->enable(pins->enable_context, false);
        vTaskDelay(pdMS_TO_TICKS(50));
        pins->enable(pins->enable_context, true);
    }
    /* Station mode, and no join of a network the modem stored before: the panel says which one. */
    bool ready = answers(modem, START_WAIT_MS) && speed_up(modem) &&
                 board_io_at_modem_command(modem, "AT+CWMODE=1\r\n", COMMAND_WAIT_MS, NULL, NULL) == BOARD_IO_AT_OK &&
                 board_io_at_modem_command(modem, "AT+CWAUTOCONN=0\r\n", COMMAND_WAIT_MS, NULL, NULL) == BOARD_IO_AT_OK;
    if (!ready) {
        ESP_LOGE(TAG, "no esp-at modem answers on UART%d (tx %d rx %d) at %d baud", pins->port, pins->tx, pins->rx, pins->baud);
        board_io_at_modem_close(modem);
        return NULL;
    }
    return modem;
}

/* The +CWJAP:<code> of a failed join. */
static void join_line(void *context, const char *line, board_io_at_line_t kind)
{
    int code = board_io_at_join_error(line);
    if (kind == BOARD_IO_AT_REPLY && code) {
        *(int *)context = code;
    }
}

bool board_io_at_modem_join(board_io_at_modem_t *modem, const char *ssid, const char *password, int *error)
{
    char command[32 + 2 * (BOARD_IO_AT_SSID_MAX + BOARD_IO_AT_PASSWORD_MAX)];
    *error = 0;
    bool joined = board_io_at_join_command(ssid, password, command, sizeof command) &&
                  board_io_at_modem_command(modem, command, JOIN_WAIT_MS, join_line, error) == BOARD_IO_AT_OK;
    if (!joined) {
        ESP_LOGW(TAG, "joining \"%s\" failed, code %d", ssid, *error);
    }
    return joined;
}

typedef struct {
    board_io_at_network_t *networks;
    size_t room, count;
} scan_t;

static void scan_line(void *context, const char *line, board_io_at_line_t kind)
{
    scan_t *scan = context;
    if (kind == BOARD_IO_AT_REPLY && scan->count < scan->room && board_io_at_scan_entry(line, &scan->networks[scan->count])) {
        scan->count++;
    }
}

size_t board_io_at_modem_scan(board_io_at_modem_t *modem, board_io_at_network_t *networks, size_t room)
{
    scan_t scan = {.networks = networks, .room = room};
    return board_io_at_modem_command(modem, "AT+CWLAP\r\n", SCAN_WAIT_MS, scan_line, &scan) == BOARD_IO_AT_OK ? scan.count : 0;
}

typedef struct {
    uint8_t *mac;
    bool found;
} mac_t;

static void mac_line(void *context, const char *line, board_io_at_line_t kind)
{
    mac_t *mac = context;
    mac->found |= kind == BOARD_IO_AT_REPLY && board_io_at_station_mac(line, mac->mac);
}

bool board_io_at_modem_mac(board_io_at_modem_t *modem, uint8_t mac[6])
{
    mac_t answer = {.mac = mac};
    return board_io_at_modem_command(modem, "AT+CIPSTAMAC?\r\n", COMMAND_WAIT_MS, mac_line, &answer) == BOARD_IO_AT_OK &&
           answer.found;
}

void board_io_at_modem_close(board_io_at_modem_t *modem)
{
    if (!modem) {
        return;
    }
    if (modem->pins.enable) {
        modem->pins.enable(modem->pins.enable_context, false);
    }
    uart_driver_delete(modem->pins.port);
    free(modem);
}
