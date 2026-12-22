/* @req HW-273. The esp-at modem's command lines and answer parsing on the host. Exits with the failure count.
 * cc -Wall -Wextra -Werror -o test_board_io_at_modem test_board_io_at_modem.c ../board_io_at_modem.c -I../include */
#include "board_io_at_modem.h"

#include <string.h>

#include "board_io_check.h"

static void check_commands(void)
{
    char out[256];
    CHECK(board_io_at_quote("a\\b\"c,d", out, sizeof out) == 12 && !strcmp(out, "\"a\\\\b\\\"c\\,d\""), "escapes: %s", out);
    CHECK(board_io_at_quote("abc", out, 6) == 5 && !strcmp(out, "\"abc\""), "a quote that just fits");
    CHECK(!board_io_at_quote("abc", out, 5), "a quote one byte short is refused");
    CHECK(board_io_at_quote("a,", out, 6) == 5 && !board_io_at_quote("a,", out, 5), "an escape that does not fit is refused");
    size_t length = board_io_at_join_command("Home,5G", "p\"w", out, sizeof out);
    CHECK(length == strlen(out) && !strcmp(out, "AT+CWJAP=\"Home\\,5G\",\"p\\\"w\"\r\n"), "join line: %s", out);
    CHECK(board_io_at_join_command("open", "", out, sizeof out) && !strcmp(out, "AT+CWJAP=\"open\",\"\"\r\n"), "an open network");
    CHECK(!board_io_at_join_command("", "x", out, sizeof out), "an empty SSID is refused");
    char longest[BOARD_IO_AT_PASSWORD_MAX + 2];
    memset(longest, 'x', sizeof longest - 1);
    longest[sizeof longest - 1] = 0;
    CHECK(!board_io_at_join_command("net", longest, out, sizeof out), "a 65-byte password is refused");
    longest[BOARD_IO_AT_PASSWORD_MAX] = 0;
    CHECK(board_io_at_join_command("net", longest, out, sizeof out), "a 64-byte password is taken");
    longest[BOARD_IO_AT_SSID_MAX + 1] = 0;
    CHECK(!board_io_at_join_command(longest, "", out, sizeof out), "a 33-byte SSID is refused");
    longest[BOARD_IO_AT_SSID_MAX] = 0;
    CHECK(board_io_at_join_command(longest, "", out, sizeof out), "a 32-byte SSID is taken");
    length = board_io_at_join_command("net", "secret", out, sizeof out);
    CHECK(length && !board_io_at_join_command("net", "secret", out, length), "a join line one byte short is refused");
    CHECK(board_io_at_join_command("net", "secret", out, length + 1) == length, "a join line that just fits");
    CHECK(board_io_at_baud_command(5000000, out, sizeof out) && !strcmp(out, "AT+UART_CUR=5000000,8,1,0,3\r\n"), "baud: %s", out);
    CHECK(!board_io_at_baud_command(5000000, out, 10), "a baud line that does not fit is refused");
}

static void check_classify(void)
{
    static const struct {
        const char *line;
        board_io_at_line_t kind;
    } rows[] = {
        {"OK", BOARD_IO_AT_OK}, {"ERROR", BOARD_IO_AT_ERROR}, {"FAIL", BOARD_IO_AT_FAIL}, {"ready", BOARD_IO_AT_READY},
        {"busy p...", BOARD_IO_AT_BUSY}, {"busy s...", BOARD_IO_AT_BUSY}, {"+CWJAP:2", BOARD_IO_AT_REPLY},
        {"WIFI GOT IP", BOARD_IO_AT_OTHER}, {"AT+CWMODE=1", BOARD_IO_AT_OTHER}, {"OKAY", BOARD_IO_AT_OTHER},
        {"+no colon", BOARD_IO_AT_OTHER}, {"SEND OK", BOARD_IO_AT_OTHER},
    };
    for (size_t row = 0; row < sizeof rows / sizeof rows[0]; row++) {
        CHECK(board_io_at_classify(rows[row].line) == rows[row].kind, "%s is kind %d", rows[row].line, rows[row].kind);
    }
}

typedef struct {
    char lines[8][BOARD_IO_AT_LINE_MAX + 1];
    board_io_at_line_t kinds[8];
    int count;
} heard_t;

static void hear(void *context, const char *line, board_io_at_line_t kind)
{
    heard_t *heard = context;
    if (heard->count < 8) {
        strcpy(heard->lines[heard->count], line);
        heard->kinds[heard->count++] = kind;
    }
}

/* Every cut of one answer delivers the same lines; an overlong line is dropped and counted, an empty one skipped. */
static void check_feed(void)
{
    static const char stream[] = "AT+CIPSTAMAC?\r\n+CIPSTAMAC:\"aa:bb:cc:dd:ee:ff\"\r\n\r\nOK\r\n";
    size_t total = sizeof stream - 1;
    for (size_t cut = 0; cut <= total; cut++) {
        board_io_at_reader_t reader = {0};
        heard_t heard = {0};
        board_io_at_feed(&reader, (const uint8_t *)stream, cut, hear, &heard);
        board_io_at_feed(&reader, (const uint8_t *)stream + cut, total - cut, hear, &heard);
        CHECK(heard.count == 3 && !strcmp(heard.lines[1], "+CIPSTAMAC:\"aa:bb:cc:dd:ee:ff\"") && heard.kinds[2] == BOARD_IO_AT_OK &&
                  reader.filled == 0 && !reader.dropped,
              "cut at %zu: %d lines", cut, heard.count);
    }
    board_io_at_reader_t reader = {0};
    heard_t heard = {0};
    char overlong[BOARD_IO_AT_LINE_MAX + 4];
    memset(overlong, 'x', sizeof overlong);
    board_io_at_feed(&reader, (const uint8_t *)overlong, sizeof overlong, hear, &heard);
    board_io_at_feed(&reader, (const uint8_t *)"\r\nOK\n", 5, hear, &heard);
    CHECK(heard.count == 1 && heard.kinds[0] == BOARD_IO_AT_OK && reader.dropped == 1, "an overlong line is dropped: %d %u",
          heard.count, (unsigned)reader.dropped);
    char longest[BOARD_IO_AT_LINE_MAX + 1];
    memset(longest, 'y', BOARD_IO_AT_LINE_MAX);
    longest[BOARD_IO_AT_LINE_MAX - 1] = '\r';
    heard.count = 0;
    board_io_at_feed(&reader, (const uint8_t *)longest, BOARD_IO_AT_LINE_MAX, hear, &heard);
    board_io_at_feed(&reader, (const uint8_t *)"\n", 1, hear, &heard);
    CHECK(heard.count == 1 && strlen(heard.lines[0]) == BOARD_IO_AT_LINE_MAX - 1 && reader.dropped == 1,
          "a line of the longest length with its \\r is kept");
}

static void check_scan(void)
{
    board_io_at_network_t network;
    CHECK(board_io_at_scan_entry("+CWLAP:(3,\"Home\",-61,\"a0:b1:c2:d3:e4:f5\",36,-1,-1,4,4,7,1,b,0)", &network) &&
              !strcmp(network.ssid, "Home") && network.rssi == -61 && network.channel == 36 && network.encryption == 3 &&
              network.bssid[0] == 0xA0 && network.bssid[5] == 0xF5,
          "a 5 GHz network");
    CHECK(board_io_at_scan_entry("+CWLAP:(0,\"a\",b\",-40\",-70,\"00:11:22:33:44:55\",6)", &network) &&
              !strcmp(network.ssid, "a\",b\",-40") && network.rssi == -70 && network.channel == 6 && network.encryption == 0,
          "an SSID with quotes and commas: %s", network.ssid);
    CHECK(board_io_at_scan_entry("+CWLAP:(4,\"say \"hi\"\",-55,\"00:11:22:33:44:55\",149)", &network) &&
              !strcmp(network.ssid, "say \"hi\"") && network.channel == 149,
          "an SSID with a quote inside: %s", network.ssid);
    CHECK(board_io_at_scan_entry("+CWLAP:(5,\"\",-90,\"00:11:22:33:44:55\",1)", &network) && !network.ssid[0],
          "a hidden network");
    CHECK(board_io_at_scan_entry("+CWLAP:(3,\"12345678901234567890123456789012\",-50,\"00:11:22:33:44:55\",11)", &network) &&
              strlen(network.ssid) == 32,
          "a 32-byte SSID");
}

static void check_scan_refusals(void)
{
    board_io_at_network_t network;
    static const char *const refused[] = {
        "+CWLAP:(3,\"123456789012345678901234567890123\",-50,\"00:11:22:33:44:55\",11)",
        "+CWLAP:(3,\"Home\",-61,\"a0:b1:c2:d3:e4\",36)", "+CWLAP:(3,\"Home\",-61,\"a0:b1:c2:d3:e4:f5\",)",
        "+CWLAP:(3,\"Home\",,\"a0:b1:c2:d3:e4:f5\",1)", "+CWLAP:(,\"Home\",-61,\"a0:b1:c2:d3:e4:f5\",1)",
        "+CWLAP:(3,\"Home\"", "+CWLAP:(3,\"Home", "+CWJAP:(3,\"Home\",-61,\"a0:b1:c2:d3:e4:f5\",1)",
        "+CWLAP:(3,\"Home\",-61,\"a0-b1:c2:d3:e4:f5\",1)", "+CWLAP:(3,\"Home\",-61,\"a0:b1:c2:d3:e4:fg\",1)",
    };
    for (size_t row = 0; row < sizeof refused / sizeof refused[0]; row++) {
        CHECK(!board_io_at_scan_entry(refused[row], &network), "refused: %s", refused[row]);
    }
}

static void check_replies(void)
{
    CHECK(board_io_at_join_error("+CWJAP:2") == BOARD_IO_AT_JOIN_WRONG_PASSWORD, "a wrong password");
    CHECK(board_io_at_join_error("+CWJAP:3") == BOARD_IO_AT_JOIN_NO_NETWORK, "no network");
    CHECK(!board_io_at_join_error("+CWJAP:\"Home\",\"a0:b1:c2:d3:e4:f5\",36,-61,0,1,3,0,1"), "the query answer is no error");
    CHECK(!board_io_at_join_error("+CWJAP:"), "an empty code");
    CHECK(!board_io_at_join_error("+CWJAP:2x"), "a code with a tail");
    CHECK(!board_io_at_join_error("+CWJAP:0"), "code 0");
    CHECK(!board_io_at_join_error("+CWLAP:2"), "another reply");
    uint8_t mac[6] = {0};
    CHECK(board_io_at_station_mac("+CIPSTAMAC:\"3c:dc:75:0a:1B:ff\"", mac) && mac[0] == 0x3C && mac[4] == 0x1B && mac[5] == 0xFF,
          "a MAC");
    CHECK(!board_io_at_station_mac("+CIPSTAMAC:\"3c:dc:75:0a:1b:ff", mac), "a MAC without its closing quote");
    CHECK(!board_io_at_station_mac("+CIPSTAMAC:\"3c:dc:75:0a:1b:ff\"x", mac), "a MAC with a tail");
    CHECK(!board_io_at_station_mac("+CIPAPMAC:\"3c:dc:75:0a:1b:ff\"", mac), "the soft-AP MAC");
}

int main(void)
{
    check_commands();
    check_classify();
    check_feed();
    check_scan();
    check_scan_refusals();
    check_replies();
    printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
    return failures;
}
