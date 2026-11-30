/* @req SEC-2 @req WEB-16. Any lines at the serial door (test_setup_door.c's panel over its doubles), and the same
 * bytes through board_io's readers of board text. */
#define main serial_door_test_main
#include "test_setup_door.c"
#undef main

#include "board_io_line.h"
#include "board_io_part.h"
#include "board_io_wake.h"

static void board_text(const char *text)
{
    int pins[BOARD_IO_POWER_MAX], levels[BOARD_IO_POWER_MAX];
    board_io_power_parse(text, pins, levels);
    board_io_out_t outputs[BOARD_IO_OUT_MAX];
    board_io_out_parse(text, outputs);
    board_io_part_t parts[BOARD_IO_PART_MAX];
    board_io_part_parse(text, parts);
    board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];
    board_io_expander_holds_parse(text, holds);
    board_io_sense_t facts[BOARD_IO_SENSE_FACTS];
    board_io_sense_parse(text, facts);
    board_io_wake_t rows[BOARD_IO_WAKE_MAX];
    board_io_wake_parse(text, rows);
    board_io_line_t line;
    char written[BOARD_IO_LINE_TEXT_BYTES];
    board_io_line_parse(text, NULL, NULL, &line);
    board_io_line_write(&line, written, sizeof written);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)   // namecheck: ok libFuzzer's name
{
    static bool quiet;
    if (!quiet) {
        quiet = true;
        if (!freopen("/dev/null", "w", stdout)) abort();   /* the door answers every line */
    }
    fake_nvs_reset();
    memset(&s_stored, 0, sizeof s_stored);
    memset(&s_prev, 0, sizeof s_prev);
    s_prev_kept = false;
    for (size_t at = 0; at < size;) {
        const uint8_t *end = memchr(data + at, '\n', size - at);
        size_t length = end ? (size_t) (end - data) - at : size - at;
        char *line = strndup((const char *) data + at, length < SETUP_LINE_MAX ? length : SETUP_LINE_MAX - 1);
        board_text(line);
        if (strncmp(line, "wifi scan", 9)) panel_setup_feed(line);   /* the scan answers from a task */
        if (s_stored.id[0]) {
            char written[SETUP_LINE_MAX];
            panel_setup_line(&s_stored, written, sizeof written);
        }
        free(line);
        at += length + 1;
    }
    return 0;
}
