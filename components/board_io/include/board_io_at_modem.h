/* @req HW-273. A Wi-Fi modem that runs Espressif's esp-at firmware behind a UART (the TRMNL X's ESP32-C5): commands are
 * text lines, answers end in OK, ERROR or FAIL. The command builders and the line parsers are IDF-free, so plain cc tests
 * them (test/test_board_io_at_modem.c); board_io_at_modem_uart.c drives the UART. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The longest answer line kept; a longer one is dropped and counted. A +CWLAP line with a 32-byte SSID is about 110. */
#define BOARD_IO_AT_LINE_MAX 160
/* esp-at's limits for AT+CWJAP: an SSID of 1 to 32 bytes, a passphrase of up to 64. */
#define BOARD_IO_AT_SSID_MAX 32
#define BOARD_IO_AT_PASSWORD_MAX 64

typedef enum {
    BOARD_IO_AT_OTHER,     /* an event or echo: WIFI CONNECTED, WIFI GOT IP, the command itself */
    BOARD_IO_AT_REPLY,     /* "+NAME:..." carrying the command's data */
    BOARD_IO_AT_OK,
    BOARD_IO_AT_ERROR,
    BOARD_IO_AT_FAIL,      /* AT+CWJAP's end after a +CWJAP:<code> line */
    BOARD_IO_AT_BUSY,      /* "busy p..." or "busy s...": the modem is still on the last command */
    BOARD_IO_AT_READY,     /* "ready": the modem (re)started */
} board_io_at_line_t;

/* AT+CWJAP's error codes (+CWJAP:<code>). */
typedef enum {
    BOARD_IO_AT_JOIN_TIMEOUT = 1,
    BOARD_IO_AT_JOIN_WRONG_PASSWORD = 2,
    BOARD_IO_AT_JOIN_NO_NETWORK = 3,
    BOARD_IO_AT_JOIN_FAILED = 4,
} board_io_at_join_error_t;

typedef struct {
    char ssid[BOARD_IO_AT_SSID_MAX + 1];
    int rssi;              /* dBm */
    int channel;           /* 36 and up is 5 GHz */
    int encryption;        /* esp-at's <ecn>: 0 open, 5 and 10 enterprise */
    uint8_t bssid[6];
} board_io_at_network_t;

/* `text` as an esp-at string argument: in double quotes, with `\`, `"` and `,` escaped by a backslash. Its length
 * without the terminating zero, or 0 when it does not fit `room`. */
size_t board_io_at_quote(const char *text, char *out, size_t room);

/* `AT+CWJAP="ssid","password"\r\n`; 0 when the SSID is empty or longer than 32 bytes, the password longer than 64, or the
 * line does not fit `room`. */
size_t board_io_at_join_command(const char *ssid, const char *password, char *out, size_t room);

/* `AT+UART_CUR=<baud>,8,1,0,3\r\n`: 8N1 with RTS and CTS, at once and not stored; 0 when it does not fit `room`. */
size_t board_io_at_baud_command(int baud, char *out, size_t room);

/* What an answer line (no line end) is. */
board_io_at_line_t board_io_at_classify(const char *line);

typedef void (*board_io_at_deliver_t)(void *context, const char *line, board_io_at_line_t kind);

typedef struct {
    char line[BOARD_IO_AT_LINE_MAX + 1];
    size_t filled;
    bool overlong;
    uint32_t dropped;      /* lines longer than BOARD_IO_AT_LINE_MAX */
} board_io_at_reader_t;

/* Bytes as the UART returns them, cut anywhere: each non-empty line, its \r removed, goes to `deliver` once. */
void board_io_at_feed(board_io_at_reader_t *reader, const uint8_t *bytes, size_t count, board_io_at_deliver_t deliver,
                      void *context);

/* A `+CWLAP:(<ecn>,"<ssid>",<rssi>,"<bssid>",<channel>,...)` line as a network; false for any other line. */
bool board_io_at_scan_entry(const char *line, board_io_at_network_t *network);

/* AT+CWJAP's `+CWJAP:<code>` failure line: the code, or 0 for any other line (the `+CWJAP:"ssid",...` query answer too). */
int board_io_at_join_error(const char *line);

/* `+CIPSTAMAC:"aa:bb:cc:dd:ee:ff"` as six bytes; false for any other line. */
bool board_io_at_station_mac(const char *line, uint8_t mac[6]);

/* The UART side (board_io_at_modem_uart.c, CONFIG_BOARD_IO_AT_MODEM). */
typedef struct {
    int port;                    /* UART number; never the console's */
    int tx, rx, rts, cts;        /* GPIOs, this chip's side; rts and cts -1 for none */
    int baud;                    /* the rate esp-at starts at */
    int fast_baud;               /* the rate set by AT+UART_CUR with RTS/CTS after the first answer; 0 keeps `baud` */
    void (*enable)(void *context, bool on);   /* the modem's EN line (an expander line), or NULL */
    void *enable_context;
} board_io_at_modem_pins_t;

typedef struct board_io_at_modem board_io_at_modem_t;

/* Restarts the modem through `enable`, opens the UART, waits for its first OK, moves to `fast_baud`, sets station mode and
 * turns off joining a stored network.
 * NULL on any failure, logged; a port another driver holds is refused, never taken over. */
board_io_at_modem_t *board_io_at_modem_open(const board_io_at_modem_pins_t *pins);

/* Sends `command` (with its \r\n) and reads until OK, ERROR or FAIL or `timeout_ms`; every other line goes to `deliver`
 * (NULL for none). The end line's kind, or BOARD_IO_AT_OTHER on a timeout. */
board_io_at_line_t board_io_at_modem_command(board_io_at_modem_t *modem, const char *command, int timeout_ms,
                                             board_io_at_deliver_t deliver, void *context);

/* Joins a network; on failure `*error` is AT+CWJAP's code (0 when the modem gave none). */
bool board_io_at_modem_join(board_io_at_modem_t *modem, const char *ssid, const char *password, int *error);

/* Scans and fills up to `room` networks; their count. */
size_t board_io_at_modem_scan(board_io_at_modem_t *modem, board_io_at_network_t *networks, size_t room);

/* The modem's station MAC. */
bool board_io_at_modem_mac(board_io_at_modem_t *modem, uint8_t mac[6]);

/* Releases the UART and turns the modem off through `enable`. */
void board_io_at_modem_close(board_io_at_modem_t *modem);
