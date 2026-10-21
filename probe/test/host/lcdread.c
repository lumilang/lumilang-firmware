/* A display controller that answers its id reads (HW-112), off unless SIM_LCD_ID=miso|sda|rd[:FAMILY] names where it
 * answers: the truth's controller, or FAMILY. SPI sits on SIM_LCD_SPI=sck,mosi,miso,cs,dc (default 10,11,12,46,4), i80 on
 * the truth's own wr rd dc cs and D0-D7. Only a powered panel answers: with the truth's rail on, when it has one. */
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sim.h"

typedef struct {
    const char *family;
    uint8_t display_id[3], id_four[3];   /* RDDID 0x04, RDID4 0xD3 */
} simulated_chip_t;

static const simulated_chip_t CHIPS[] = {
    {"ST7789", {0x85, 0x85, 0x52}, {0x00, 0x00, 0x00}},
    {"ILI9341", {0x00, 0x00, 0x00}, {0x00, 0x93, 0x41}},
    {"ST7796", {0x00, 0x00, 0x00}, {0x00, 0x77, 0x96}},
    {"GC9A01", {0x00, 0x9A, 0x01}, {0x00, 0x00, 0x00}},
};

enum { PATH_OFF, PATH_MISO, PATH_SDA, PATH_READ_STROBE };

static struct {
    bool configured;
    int path;
    const simulated_chip_t *chip;
    int clock, data_out, data_in, chip_select, command_select, write, read, data[8];
    int bits, shifted, dummy, sent, present;   /* present: the level or byte on the bus now, -1 for none */
    bool reading, last_clock, last_write, last_read;
    uint8_t answer[4];
} s_lcd;

static int host_level(int gpio)
{
    return gpio < 0 ? 0 : g_gpio.mode[gpio] == GM_INPUT ? 1 : g_gpio.out[gpio];
}

static void configure(void)
{
    s_lcd.configured = true;
    const char *named = getenv("SIM_LCD_ID");
    if (!named) {
        return;
    }
    s_lcd.path = !strncmp(named, "miso", 4) ? PATH_MISO : !strncmp(named, "sda", 3) ? PATH_SDA : !strncmp(named, "rd", 2) ? PATH_READ_STROBE : PATH_OFF;
    const char *family = strchr(named, ':') ? strchr(named, ':') + 1 : T.controller;
    for (size_t row = 0; family && row < sizeof CHIPS / sizeof CHIPS[0]; row++) {
        s_lcd.chip = !strncasecmp(family, CHIPS[row].family, strlen(CHIPS[row].family)) ? &CHIPS[row] : s_lcd.chip;
    }
    const char *spi = getenv("SIM_LCD_SPI") ? getenv("SIM_LCD_SPI") : "10,11,12,46,4";
    char *end = (char *) spi;
    int *serial[5] = {&s_lcd.clock, &s_lcd.data_out, &s_lcd.data_in, &s_lcd.chip_select, &s_lcd.command_select};
    for (int slot = 0; slot < 5; slot++) {
        *serial[slot] = (int) strtol(end, &end, 10);
        end += *end == ',';
    }
    s_lcd.data_in = s_lcd.path == PATH_SDA ? s_lcd.data_out : s_lcd.data_in;
    s_lcd.write = T.sig[0], s_lcd.read = T.sig[1];
    if (s_lcd.path == PATH_READ_STROBE) {
        s_lcd.command_select = T.sig[2], s_lcd.chip_select = T.sig[3];
    }
    for (int line = 0; line < 8; line++) {
        s_lcd.data[line] = T.data[line];
    }
    s_lcd.present = -1;
}

static bool powered(void)
{
    return s_lcd.chip && (T.rail_pin < 0 || world_rail_on());
}

static void command_taken(int command)
{
    bool id = command == 0x04 || command == 0xD3;
    s_lcd.reading = id && host_level(s_lcd.command_select) == 0;
    const uint8_t *bytes = command == 0x04 ? s_lcd.chip->display_id : s_lcd.chip->id_four;
    memcpy(s_lcd.answer, bytes, 3);
    s_lcd.answer[3] = 0;
    s_lcd.dummy = 1;
    s_lcd.sent = 0;
    s_lcd.present = -1;
}

static void serial_written(void)
{
    bool clock = host_level(s_lcd.clock);
    if (host_level(s_lcd.chip_select)) {
        s_lcd.bits = s_lcd.shifted = 0;
        s_lcd.reading = false;
        s_lcd.present = -1;
    } else if (clock && !s_lcd.last_clock && s_lcd.reading) {
        s_lcd.present = s_lcd.dummy ? -1 : s_lcd.sent < 32 ? s_lcd.answer[s_lcd.sent / 8] >> (7 - s_lcd.sent % 8) & 1 : 1;
        s_lcd.sent += !s_lcd.dummy;
        s_lcd.dummy = 0;
    } else if (clock && !s_lcd.last_clock) {
        s_lcd.shifted = s_lcd.shifted << 1 | host_level(s_lcd.data_out);
        if (++s_lcd.bits == 8) {
            command_taken(s_lcd.shifted & 0xFF);
            s_lcd.bits = s_lcd.shifted = 0;
        }
    }
    s_lcd.last_clock = clock;
}

static void parallel_written(void)
{
    bool write = host_level(s_lcd.write), read = host_level(s_lcd.read);
    if (host_level(s_lcd.chip_select)) {
        s_lcd.reading = false;
    } else if (write && !s_lcd.last_write) {
        int command = 0;
        for (int line = 0; line < 8; line++) {
            command |= host_level(s_lcd.data[line]) << line;
        }
        command_taken(command);
    } else if (!read && s_lcd.last_read && s_lcd.reading) {
        s_lcd.present = s_lcd.dummy ? 0x5A : s_lcd.sent < 4 ? s_lcd.answer[s_lcd.sent] : 0xFF;   /* the dummy read is junk */
        s_lcd.sent += !s_lcd.dummy;
        s_lcd.dummy = 0;
    }
    s_lcd.last_write = write;
    s_lcd.last_read = read;
}

void lcdread_written(int gpio)
{
    (void) gpio;
    if (!s_lcd.configured) {
        configure();
    }
    if (s_lcd.path == PATH_READ_STROBE) {
        parallel_written();
    } else if (s_lcd.path != PATH_OFF) {
        serial_written();
    }
}

int lcdread_level(int gpio)
{
    if (s_lcd.path == PATH_OFF || !s_lcd.reading || s_lcd.present < 0 || !powered() || g_gpio.mode[gpio] != GM_INPUT) {
        return -1;
    }
    if (s_lcd.path != PATH_READ_STROBE) {
        return gpio == s_lcd.data_in ? s_lcd.present : -1;
    }
    for (int line = 0; line < 8; line++) {
        if (gpio == s_lcd.data[line] && !host_level(s_lcd.read)) {
            return s_lcd.present >> line & 1;
        }
    }
    return -1;
}
