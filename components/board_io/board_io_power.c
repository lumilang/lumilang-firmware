/* @req HW-83. Strict on purpose: a value the panel drives at boot is refused whole, never half read. */
#include "board_io_power.h"

#include <stdbool.h>
#include <string.h>

/* A GPIO number at *at, 0-48 with no leading zero; -1 when there is none. */
static int gpio_at(const char **at)
{
    const char *text = *at;
    if (text[0] < '0' || text[0] > '9' || (text[0] == '0' && text[1] >= '0' && text[1] <= '9')) {
        return -1;
    }
    int gpio = text[0] - '0';
    if (text[1] >= '0' && text[1] <= '9') {
        gpio = gpio * 10 + text[1] - '0';
        text++;
    }
    *at = text + 1;
    return gpio <= 48 ? gpio : -1;
}

/* One `G:L` at *at and the comma after it, unless it ends the text; false on anything else. */
static bool pair_at(const char **at, int *gpio, int *level)
{
    *gpio = gpio_at(at);
    const char *text = *at;
    if (*gpio < 0 || text[0] != ':' || (text[1] != '0' && text[1] != '1')) {
        return false;
    }
    *level = text[1] - '0';
    *at = text + 2 + (text[2] == ',');
    return !text[2] || (text[2] == ',' && text[3]);
}

int board_io_power_parse(const char *text, int *pins, int *levels)
{
    if (!text || strlen(text) >= BOARD_IO_POWER_TEXT) {
        return -1;
    }
    int count = 0;
    for (const char *at = text; *at; count++) {
        if (count == BOARD_IO_POWER_MAX || !pair_at(&at, &pins[count], &levels[count])) {
            return -1;
        }
        for (int earlier = 0; earlier < count; earlier++) {
            if (pins[earlier] == pins[count]) {
                return -1;
            }
        }
    }
    return count;
}
