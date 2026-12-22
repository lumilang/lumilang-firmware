/* @req HW-273. See board_io_at_modem.h: esp-at command lines and answer parsing, with no ESP-IDF in it. */
#include "board_io_at_modem.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(BOARD_IO_AT_LINE_MAX >= sizeof "+CWLAP:(10,\"\",-100,\"00:00:00:00:00:00\",165)" + BOARD_IO_AT_SSID_MAX,
               "a scan line with the longest SSID fits the reader");

size_t board_io_at_quote(const char *text, char *out, size_t room)
{
    size_t length = 0;
    if (room < 3) {
        return 0;
    }
    out[length++] = '"';
    for (; *text; text++) {
        bool escaped = *text == '\\' || *text == '"' || *text == ',';
        if (length + escaped + 1 + 2 > room) {
            return 0;
        }
        if (escaped) {
            out[length++] = '\\';
        }
        out[length++] = *text;
    }
    out[length++] = '"';
    out[length] = 0;
    return length;
}

size_t board_io_at_join_command(const char *ssid, const char *password, char *out, size_t room)
{
    size_t ssid_length = strlen(ssid);
    if (!ssid_length || ssid_length > BOARD_IO_AT_SSID_MAX || strlen(password) > BOARD_IO_AT_PASSWORD_MAX ||
        room < sizeof "AT+CWJAP=,\r\n") {
        return 0;
    }
    size_t length = (size_t)snprintf(out, room, "AT+CWJAP=");
    size_t quoted = board_io_at_quote(ssid, out + length, room - length);
    if (!quoted || (length += quoted) + 1 >= room) {
        return 0;
    }
    out[length++] = ',';
    quoted = board_io_at_quote(password, out + length, room - length);
    if (!quoted || (length += quoted) + 2 >= room) {
        return 0;
    }
    memcpy(out + length, "\r\n", 3);
    return length + 2;
}

size_t board_io_at_baud_command(int baud, char *out, size_t room)
{
    int length = snprintf(out, room, "AT+UART_CUR=%d,8,1,0,3\r\n", baud);
    return length > 0 && (size_t)length < room ? (size_t)length : 0;
}

board_io_at_line_t board_io_at_classify(const char *line)
{
    static const struct {
        const char *text;
        board_io_at_line_t kind;
    } whole[] = {{"OK", BOARD_IO_AT_OK}, {"ERROR", BOARD_IO_AT_ERROR}, {"FAIL", BOARD_IO_AT_FAIL}, {"ready", BOARD_IO_AT_READY}};
    for (size_t row = 0; row < sizeof whole / sizeof whole[0]; row++) {
        if (!strcmp(line, whole[row].text)) {
            return whole[row].kind;
        }
    }
    if (!strncmp(line, "busy ", 5)) {
        return BOARD_IO_AT_BUSY;
    }
    return line[0] == '+' && strchr(line, ':') ? BOARD_IO_AT_REPLY : BOARD_IO_AT_OTHER;
}

void board_io_at_feed(board_io_at_reader_t *reader, const uint8_t *bytes, size_t count, board_io_at_deliver_t deliver,
                      void *context)
{
    for (size_t index = 0; index < count; index++) {
        if (bytes[index] != '\n') {
            if (reader->filled < BOARD_IO_AT_LINE_MAX) {
                reader->line[reader->filled++] = (char)bytes[index];
            } else {
                reader->overlong = true;
            }
            continue;
        }
        if (reader->filled && reader->line[reader->filled - 1] == '\r') {
            reader->filled--;
        }
        reader->line[reader->filled] = 0;
        if (reader->overlong) {
            reader->dropped++;
        } else if (reader->filled) {
            deliver(context, reader->line, board_io_at_classify(reader->line));
        }
        reader->filled = 0;
        reader->overlong = false;
    }
}

/* "aa:bb:cc:dd:ee:ff" at `text`; false unless all six hex pairs and their colons are there. */
static bool read_mac(const char *text, uint8_t mac[6])
{
    for (int byte_index = 0; byte_index < 6; byte_index++) {
        const char *pair = text + byte_index * 3;
        if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1]) || (byte_index < 5 && pair[2] != ':')) {
            return false;
        }
        char hex[3] = {pair[0], pair[1], 0};
        mac[byte_index] = (uint8_t)strtoul(hex, NULL, 16);
    }
    return true;
}

bool board_io_at_scan_entry(const char *line, board_io_at_network_t *network)
{
    static const char prefix[] = "+CWLAP:(";
    if (strncmp(line, prefix, sizeof prefix - 1)) {
        return false;
    }
    char *end;
    long encryption = strtol(line + sizeof prefix - 1, &end, 10);
    if (end == line + sizeof prefix - 1 || strncmp(end, ",\"", 2)) {
        return false;
    }
    const char *ssid = end + 2;
    /* An SSID may hold quotes and commas unescaped: its end is the first `",<rssi>,"<bssid>",<channel>` after it. */
    for (const char *close = strchr(ssid, '"'); close; close = strchr(close + 1, '"')) {
        if (close[1] != ',') {
            continue;
        }
        long rssi = strtol(close + 2, &end, 10);
        if (end == close + 2 || strncmp(end, ",\"", 2) || !read_mac(end + 2, network->bssid) ||
            strncmp(end + 2 + 17, "\",", 2)) {
            continue;
        }
        const char *channel_text = end + 2 + 17 + 2;
        long channel = strtol(channel_text, &end, 10);
        size_t ssid_length = (size_t)(close - ssid);
        if (end == channel_text || ssid_length > BOARD_IO_AT_SSID_MAX) {
            return false;
        }
        memcpy(network->ssid, ssid, ssid_length);
        network->ssid[ssid_length] = 0;
        network->rssi = (int)rssi;
        network->channel = (int)channel;
        network->encryption = (int)encryption;
        return true;
    }
    return false;
}

int board_io_at_join_error(const char *line)
{
    static const char prefix[] = "+CWJAP:";
    if (strncmp(line, prefix, sizeof prefix - 1)) {
        return 0;
    }
    char *end;
    long code = strtol(line + sizeof prefix - 1, &end, 10);
    return end != line + sizeof prefix - 1 && !*end && code > 0 && code < 256 ? (int)code : 0;
}

bool board_io_at_station_mac(const char *line, uint8_t mac[6])
{
    static const char prefix[] = "+CIPSTAMAC:\"";
    const char *text = line + sizeof prefix - 1;
    return !strncmp(line, prefix, sizeof prefix - 1) && read_mac(text, mac) && !strcmp(text + 17, "\"");
}
