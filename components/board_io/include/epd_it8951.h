/* @req HW-241. The IT8951 e-paper timing controller's host protocol over SPI, portable so test_board_io_epd.c checks it on the host;
 * epd_panel.c sends it over esp_lcd with 16-bit commands and no D/C line. Packets, commands and registers: ITE IT8951 (D version)
 * datasheet V0.2.4.3 sections 7.4.2 and 7.5; the init order, packed writes, VCOM 0x0039 and LUTAFSR follow Seeed's and
 * M5Stack's MIT-licensed IT8951 drivers. Written here; their code supplied facts only. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "epd_uc8179.h"   /* epd_uc8179_diff: the changed rectangle of two 1 bpp frames */

/* One packet in one chip-select frame: the 16-bit preamble, then `length` bytes. */
typedef void (*epd_it8951_send_t)(void *context, int preamble, const uint8_t *data, size_t length);
/* One read packet (preamble 0x1000, a dummy word, then `count` words MSB first); false when the bus refused it. */
typedef bool (*epd_it8951_read_t)(void *context, uint16_t *words, size_t count);

#define IT_PREAMBLE_COMMAND 0x6000
#define IT_PREAMBLE_WRITE 0x0000
#define IT_PREAMBLE_READ 0x1000

#define IT_COMMAND_RUN 0x0001
#define IT_COMMAND_SLEEP 0x0003
#define IT_COMMAND_READ_REGISTER 0x0010
#define IT_COMMAND_WRITE_REGISTER 0x0011
#define IT_COMMAND_LOAD_AREA 0x0021
#define IT_COMMAND_LOAD_END 0x0022
#define IT_COMMAND_DISPLAY_AREA 0x0034
#define IT_COMMAND_VOLTAGE 0x0039
#define IT_COMMAND_DEVICE_INFO 0x0302

#define IT_REGISTER_PACKING 0x0004   /* 1: packed writes */
#define IT_REGISTER_IMAGE_ADDRESS 0x0208     /* image buffer address, low word; high word at +2 */
#define IT_REGISTER_REFRESHING 0x1224   /* non-zero while a LUT engine runs a refresh */

#define IT_VOLTAGE_GET 0
#define IT_VOLTAGE_SET 1           /* sets it until reset; 2 also stores it in the controller's flash, which is not done here */
#define IT_MODE_DIRECT 1            /* two levels, fast, for partial refreshes of black and white */
#define IT_MODE_GREYS 2          /* sixteen greys, flashing, clears ghosts */
#define IT_LOAD_FOUR_BITS 0x0120     /* LD_IMG argument: big endian (first pixel in a word's top nibble), 4 bpp, no rotation */
#define IT_INFO_WORDS 20

/* Full GC16 refresh every this many DU partials: DU leaves ghosts a full one clears. */
#define EPD_IT_PARTIALS_PER_FULL 10

typedef enum { EPD_IT_OK, EPD_IT_NO_ANSWER, EPD_IT_OTHER_SIZE } epd_it8951_status_t;

typedef struct {
    epd_it8951_send_t send;
    epd_it8951_read_t read;
    void *context;
    uint8_t *packet;       /* the pixel packet being filled; packet_size a multiple of 4, at least 16 */
    size_t packet_size;
    int width, height;     /* the controller's frame, width a multiple of 8 */
    bool mirror_x, mirror_y;
    int voltage_millivolts;           /* to set when the controller holds another; 0 keeps its own */
    int partials;          /* since the last full refresh; -1 until the glass holds a known image */
    /* What GET_DEV_INFO and VCOM reads answered; -1 not read. */
    int info_width, info_height, voltage_found_millivolts, voltage_after_millivolts;
    uint32_t image_address;
    char firmware[17], lut[17];
} epd_it8951_t;

static inline void it_command(const epd_it8951_t *controller, uint16_t command)
{
    controller->send(controller->context, IT_PREAMBLE_COMMAND, (const uint8_t[]) {(uint8_t) (command >> 8), (uint8_t) command}, 2);
}

/* Argument words, each its own write packet behind HRDY, as every reference driver sends them (M5GFX polls HRDY per
 * word, Seeed, Waveshare and GxEPD2 send one packet per word). */
static inline void it_words(const epd_it8951_t *controller, const uint16_t *words, size_t count)
{
    for (size_t index = 0; index < count; index++) {
        controller->send(controller->context, IT_PREAMBLE_WRITE, (const uint8_t[]) {(uint8_t) (words[index] >> 8), (uint8_t) words[index]}, 2);
    }
}

static inline void it_write_register(const epd_it8951_t *controller, uint16_t address, uint16_t value)
{
    it_command(controller, IT_COMMAND_WRITE_REGISTER);
    it_words(controller, (const uint16_t[]) {address, value}, 2);
}

/* 0xffff when the read failed: what a floating MISO reads too. */
static inline uint16_t it_read_register(const epd_it8951_t *controller, uint16_t address)
{
    uint16_t value = 0xffff;
    it_command(controller, IT_COMMAND_READ_REGISTER);
    it_words(controller, &address, 1);
    return controller->read(controller->context, &value, 1) ? value : 0xffff;
}

static inline int it_read_voltage(const epd_it8951_t *controller)
{
    uint16_t value = 0;
    it_command(controller, IT_COMMAND_VOLTAGE);
    it_words(controller, (const uint16_t[]) {IT_VOLTAGE_GET}, 1);
    return controller->read(controller->context, &value, 1) ? value : -1;
}

/* A string of eight words, each word's low byte first as the vendors read it. */
static inline void it_text(char *out, const uint16_t *words)
{
    for (int index = 0; index < 8; index++) {
        out[2 * index] = (char) (words[index] & 0xff);
        out[2 * index + 1] = (char) (words[index] >> 8);
    }
    out[16] = '\0';
}

/* After a hardware reset: run, read what the controller says it drives, pack writes, and keep or set VCOM. VCOM is read
 * before any write, since panels differ and a controller may ignore the write; voltage_after_millivolts says what it holds then. */
static inline epd_it8951_status_t epd_it8951_init(epd_it8951_t *controller)
{
    uint16_t info[IT_INFO_WORDS] = {0};
    controller->partials = -1;
    controller->voltage_found_millivolts = controller->voltage_after_millivolts = -1;
    it_command(controller, IT_COMMAND_RUN);
    it_command(controller, IT_COMMAND_DEVICE_INFO);
    bool answered = controller->read(controller->context, info, IT_INFO_WORDS);
    controller->info_width = info[0];
    controller->info_height = info[1];
    controller->image_address = info[2] | (uint32_t) info[3] << 16;
    it_text(controller->firmware, info + 4);
    it_text(controller->lut, info + 12);
    if (!answered || !info[0] || info[0] == 0xffff || !controller->image_address || controller->image_address == 0xffffffffu) {
        return EPD_IT_NO_ANSWER;
    }
    it_write_register(controller, IT_REGISTER_PACKING, 1);
    controller->voltage_found_millivolts = controller->voltage_after_millivolts = it_read_voltage(controller);
    if (controller->voltage_millivolts > 0 && controller->voltage_found_millivolts != controller->voltage_millivolts) {
        it_command(controller, IT_COMMAND_VOLTAGE);
        it_words(controller, (const uint16_t[]) {IT_VOLTAGE_SET, (uint16_t) controller->voltage_millivolts}, 2);
        controller->voltage_after_millivolts = it_read_voltage(controller);
    }
    return controller->info_width == controller->width && controller->info_height == controller->height ? EPD_IT_OK : EPD_IT_OTHER_SIZE;
}

/* One source byte (8 pixels, the leftmost in bit 7, 1 = white) as four 4 bpp bytes for a big-endian load: the first
 * pixel in the high nibble, as M5GFX's Panel_IT8951 packs them; `reversed` takes the pixels from bit 0 up. */
static inline void it_expand(uint8_t pixels, bool reversed, uint8_t *out)
{
    for (int pair = 0; pair < 4; pair++) {
        int first = reversed ? 2 * pair : 7 - 2 * pair, second = reversed ? first + 1 : first - 1;
        out[pair] = (uint8_t) ((pixels >> first & 1 ? 0xf0 : 0) | (pixels >> second & 1 ? 0x0f : 0));
    }
}

/* One whole 1 bpp frame (rows top to bottom, 1 = white) into the controller's image buffer, then its refresh: GC16 over the
 * whole glass when `shown` is NULL or a full one is due, else DU over the rectangle that changed. Returns false, sending
 * nothing, when the frame equals `shown`. The refresh runs on after this returns: LUTAFSR says when it is done. */
static inline bool epd_it8951_frame(epd_it8951_t *controller, const uint8_t *frame, const uint8_t *shown, bool *full)
{
    int stride = controller->width / 8;
    epd_uc_win_t window = {0, stride - 1, 0, controller->height - 1};
    *full = !shown || controller->partials < 0 || controller->partials >= EPD_IT_PARTIALS_PER_FULL;
    if (!*full && !epd_uc8179_diff(shown, frame, controller->width, controller->height, &window)) {
        return false;
    }
    int bytes = window.bx1 - window.bx0 + 1, rows = window.y1 - window.y0 + 1;
    uint16_t x = (uint16_t) (8 * (controller->mirror_x ? stride - 1 - window.bx1 : window.bx0));
    uint16_t y = (uint16_t) (controller->mirror_y ? controller->height - 1 - window.y1 : window.y0);
    uint16_t area[5] = {IT_LOAD_FOUR_BITS, x, y, (uint16_t) (8 * bytes), (uint16_t) rows};
    it_write_register(controller, IT_REGISTER_IMAGE_ADDRESS + 2, (uint16_t) (controller->image_address >> 16));
    it_write_register(controller, IT_REGISTER_IMAGE_ADDRESS, (uint16_t) controller->image_address);
    it_command(controller, IT_COMMAND_LOAD_AREA);
    it_words(controller, area, 5);
    size_t used = 0;
    for (int row = 0; row < rows; row++) {
        const uint8_t *line = frame + (size_t) (controller->mirror_y ? window.y1 - row : window.y0 + row) * stride;
        for (int column = 0; column < bytes; column++) {
            it_expand(line[controller->mirror_x ? window.bx1 - column : window.bx0 + column], controller->mirror_x, controller->packet + used);
            used += 4;
            if (used == controller->packet_size) {
                controller->send(controller->context, IT_PREAMBLE_WRITE, controller->packet, used);
                used = 0;
            }
        }
    }
    if (used) {
        controller->send(controller->context, IT_PREAMBLE_WRITE, controller->packet, used);
    }
    it_command(controller, IT_COMMAND_LOAD_END);
    it_command(controller, IT_COMMAND_DISPLAY_AREA);
    it_words(controller, (const uint16_t[]) {x, y, area[3], area[4], *full ? IT_MODE_GREYS : IT_MODE_DIRECT}, 5);
    controller->partials = *full ? 0 : controller->partials + 1;
    return true;
}

/* A refresh still runs, or the controller did not answer. */
static inline bool epd_it8951_busy(const epd_it8951_t *controller)
{
    return it_read_register(controller, IT_REGISTER_REFRESHING) != 0;
}

/* Waking needs a hardware reset and init, and the next frame is full. */
static inline void epd_it8951_sleep(epd_it8951_t *controller)
{
    it_command(controller, IT_COMMAND_SLEEP);
    controller->partials = -1;
}
