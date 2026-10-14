/* @req HW-83. Every form board_io_power_parse() takes and refuses.
 * cc -Wall -Wextra -Werror -o test_board_io_power test_board_io_power.c ../board_io_power.c -I../include */
#include "board_io_power.h"

#include <stdio.h>

static int failures;

static void expect(const char *text, int count, const int *pins, const int *levels)
{
    int got_pins[BOARD_IO_POWER_MAX], got_levels[BOARD_IO_POWER_MAX];
    int got = board_io_power_parse(text, got_pins, got_levels);
    int same = got == count;
    for (int pair = 0; same && pair < count; pair++) {
        same = got_pins[pair] == pins[pair] && got_levels[pair] == levels[pair];
    }
    if (!same) {
        failures++;
        printf("FAIL \"%s\": got %d, wanted %d\n", text ? text : "(null)", got, count);
    }
}

int main(void)
{
    expect("", 0, NULL, NULL);
    expect("15:1", 1, (int[]) {15}, (int[]) {1});
    expect("0:0", 1, (int[]) {0}, (int[]) {0});
    expect("48:1", 1, (int[]) {48}, (int[]) {1});
    expect("15:1,16:0", 2, (int[]) {15, 16}, (int[]) {1, 0});
    expect("48:1,47:0,46:1,45:0", 4, (int[]) {48, 47, 46, 45}, (int[]) {1, 0, 1, 0});
    static const char *const REFUSED[] = {
        NULL, "15", "15:", "15:2", "15:1,", ",15:1", "15:1,,16:0", "15:1,15:0", "49:1", "100:1", "015:1",
        "-1:1", "15:1 ", " 15:1", "15=1", "15:10", "15:1;16:0", "a:1", "1:1,2:1,3:1,4:1,5:1", "15:01",
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        expect(REFUSED[index], -1, NULL, NULL);
    }
    printf("%s\n", failures ? "board_io_power: FAILED" : "board_io_power: ok");
    return failures != 0;
}
