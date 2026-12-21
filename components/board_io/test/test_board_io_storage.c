/* @req HW-220. board_io_storage_line_parse()'s grammar, the row lookup and the SDMMC slot pick, on the host; test_board_io_storage.py
 * builds it and holds every row to its reference entry with `row-equals-line ID LINE`. */
#include "board_io_storage.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static int failures;

static bool same(const board_io_storage_wiring_t *left, const board_io_storage_wiring_t *right)
{
    return left->bus == right->bus && left->width == right->width && !memcmp(left->pins, right->pins, sizeof left->pins)
           && left->select_address == right->select_address && left->select_pin == right->select_pin
           && left->select_level == right->select_level && left->supply_channel == right->supply_channel;
}

static void expect(const char *line, bool taken, board_io_storage_wiring_t want)
{
    board_io_storage_wiring_t got;
    char reason[BOARD_IO_STORAGE_REASON_MAX] = "";
    bool parsed = board_io_storage_line_parse(line, &got, reason, sizeof reason) == 0;
    if (parsed != taken || (taken && !same(&got, &want)) || (!taken && (!reason[0] || got.bus != BOARD_IO_STORAGE_NONE))) {
        failures++;
        printf("FAIL \"%s\": %s (%s)\n", line, parsed ? "taken" : "refused", reason);
    }
}

static void expect_refused(const char *line)
{
    expect(line, false, (board_io_storage_wiring_t) {0});
}

static void grammar(void)
{
    expect("sdmmc=14,15,2", true, (board_io_storage_wiring_t) {.bus = BOARD_IO_STORAGE_SDMMC, .width = 1, .pins = {14, 15, 2, -1, -1, -1}});
    expect("sdmmc=43,44,39,40,41,42 sdldo=4", true,
           (board_io_storage_wiring_t) {.bus = BOARD_IO_STORAGE_SDMMC, .width = 4, .pins = {43, 44, 39, 40, 41, 42}, .supply_channel = 4});
    expect("sdspi=18,23,19,5", true, (board_io_storage_wiring_t) {.bus = BOARD_IO_STORAGE_SPI, .width = 1, .pins = {18, 23, 19, 5, -1, -1}});
    expect("sdspi=12,11,13,-1 sdcs=0x24:4:0", true,
           (board_io_storage_wiring_t) {.bus = BOARD_IO_STORAGE_SPI, .width = 1, .pins = {12, 11, 13, -1, -1, -1}, .select_address = 0x24, .select_pin = 4});
    expect("  sdcs=0x24:4:1   sdspi=12,11,13,-1 ", true,
           (board_io_storage_wiring_t) {.bus = BOARD_IO_STORAGE_SPI, .width = 1, .pins = {12, 11, 13, -1, -1, -1}, .select_address = 0x24, .select_pin = 4,
                                        .select_level = 1});
    expect("sdmmc=0,54,1", true, (board_io_storage_wiring_t) {.bus = BOARD_IO_STORAGE_SDMMC, .width = 1, .pins = {0, 54, 1, -1, -1, -1}});
    const char *refused[] = {
        "", "sdldo=4", "sdmmc=14,15", "sdmmc=14,15,2,4", "sdmmc=14,15,2,4,12", "sdmmc=14,15,2,4,12,13,9", "sdmmc=14,15,55",
        "sdmmc=14,15,02", "sdmmc=14,15,-1", "sdmmc=14,15,+2", "sdmmc=14,15,2,", "sdmmc=14,15,2 sdmmc=14,15,2", "sdmmc=14,15,14",
        "sdmmc=14,15,2 sdspi=18,23,19,5", "sdspi=18,23,19", "sdspi=18,23,-1,5", "sdspi=18,23,19,-1", "sdspi=18,23,19,5 sdcs=0x24:4:0",
        "sdmmc=14,15,2 sdcs=0x24:4:0", "sdspi=12,11,13,-1 sdcs=0x24:4:2", "sdspi=12,11,13,-1 sdcs=0x24:4:0,0x24:5:0", "sdmmc=14,15,2 sdldo=0",
        "sdmmc=14,15,2 sdldo=5", "sdmmc=14,15,2 sdldo=44", "sdmmc=14,15,2 sd=1", "sdmmc", "sdmmc=", "=14", "sdmmc=14,15,2 sdldo=4 sdldo=4",
        "sdspi=18,18,19,5", "sdmmc=1234567890123456789012345678901234567890",
    };
    for (size_t line = 0; line < sizeof refused / sizeof refused[0]; line++) {
        expect_refused(refused[line]);
    }
}

static void lookup(void)
{
    const board_io_storage_wiring_t *row = board_io_storage_for_board("WAVESHARE-ESP32-P4-WIFI6-TOUCH-LCD-7");
    if (!row || row->supply_channel != 4 || row->width != 4) {
        failures++;
        printf("FAIL: the id lookup forgives case and dashes\n");
    }
    if (board_io_storage_for_board("waveshare_esp32_p4_wifi6_touch_lcd_7b") || board_io_storage_for_board(NULL)
        || board_io_storage_for_board("waveshare_esp32_s3_touch_lcd_35")) {
        failures++;
        printf("FAIL: a longer id, no id, or a board whose revisions differ found a row\n");
    }
}

static void slot(void)
{
    static const int esp32[2][BOARD_IO_STORAGE_PINS] = {{6, 11, 7, 8, 9, 10}, {14, 15, 2, 4, 12, 13}};
    static const int esp32p4[2][BOARD_IO_STORAGE_PINS] = {{43, 44, 39, 40, 41, 42}, {-1, -1, -1, -1, -1, -1}};
    static const int esp32s3[2][BOARD_IO_STORAGE_PINS] = {{-1, -1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1, -1}};
    board_io_storage_wiring_t wiring;
    char reason[BOARD_IO_STORAGE_REASON_MAX];
    const struct {
        const char *line;
        const int (*fixed)[BOARD_IO_STORAGE_PINS];
        int want;
    } cases[] = {
        {"sdmmc=14,15,2,4,12,13", esp32, 1}, {"sdmmc=14,15,2", esp32, 1}, {"sdmmc=12,11,13", esp32, -1}, {"sdmmc=14,15,2,4,12,5", esp32, -1},
        {"sdmmc=43,44,39,40,41,42", esp32p4, 0}, {"sdmmc=43,44,39", esp32p4, 0}, {"sdmmc=12,11,13", esp32p4, 1}, {"sdmmc=12,11,13", esp32s3, 1},
        {"sdspi=18,23,19,5", esp32s3, -1},
    };
    for (size_t row = 0; row < sizeof cases / sizeof cases[0]; row++) {
        board_io_storage_line_parse(cases[row].line, &wiring, reason, sizeof reason);
        int got = board_io_storage_slot(&wiring, cases[row].fixed, 2);
        if (got != cases[row].want) {
            failures++;
            printf("FAIL slot \"%s\": %d, wanted %d\n", cases[row].line, got, cases[row].want);
        }
    }
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "row-equals-line")) {
        board_io_storage_wiring_t wiring;
        char reason[BOARD_IO_STORAGE_REASON_MAX] = "";
        const board_io_storage_wiring_t *row = board_io_storage_for_board(argv[2]);
        if (board_io_storage_line_parse(argv[3], &wiring, reason, sizeof reason)) {
            printf("the reference line \"%s\" is refused: %s\n", argv[3], reason);
            return 1;
        }
        printf("%s\n", !row ? "no row" : same(row, &wiring) ? "equal" : "the row differs from the reference line");
        return row && same(row, &wiring) ? 0 : 1;
    }
    grammar();
    lookup();
    slot();
    printf("board_io storage: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
