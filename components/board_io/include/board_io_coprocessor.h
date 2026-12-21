/* @req HW-215. A co-processor on a UART that frames packets with COBS (a zero byte ends each frame): a type byte, then
 * its payload. The codec and the reader are IDF-free, so plain cc tests them (test/test_board_io_coprocessor.c);
 * board_io_coprocessor_uart.c opens the UART. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A decoded packet: the type byte and up to 31 payload bytes, the most Seeed's ESP32 side sends; a longer one is dropped. */
#define BOARD_IO_COPROCESSOR_PACKET_MAX 32
/* COBS adds one code byte per 254 data bytes, and the frame ends with a zero. */
#define BOARD_IO_COPROCESSOR_FRAME_MAX (BOARD_IO_COPROCESSOR_PACKET_MAX + 2)

/* The packet types of the SenseCAP Indicator's RP2040 link: commands from the ESP32 (0xAx), readings back (0xBx, a float). */
typedef enum {
    BOARD_IO_COPROCESSOR_COLLECT_INTERVAL = 0xA0,
    BOARD_IO_COPROCESSOR_BEEP_ON = 0xA1,
    BOARD_IO_COPROCESSOR_BEEP_OFF = 0xA2,
    BOARD_IO_COPROCESSOR_SHUTDOWN = 0xA3,
    BOARD_IO_COPROCESSOR_POWER_ON = 0xA4,
    BOARD_IO_COPROCESSOR_CO2_TEMPERATURE = 0xB0,
    BOARD_IO_COPROCESSOR_CO2_HUMIDITY = 0xB1,
    BOARD_IO_COPROCESSOR_CO2_PPM = 0xB2,
    BOARD_IO_COPROCESSOR_TEMPERATURE = 0xB3,
    BOARD_IO_COPROCESSOR_HUMIDITY = 0xB4,
    BOARD_IO_COPROCESSOR_VOC_INDEX = 0xB5,
} board_io_coprocessor_type_t;

/* `length` bytes as one frame with its closing zero; the frame's length, or 0 when it would not fit `room`. */
size_t board_io_cobs_encode(const uint8_t *packet, size_t length, uint8_t *frame, size_t room);

/* One frame without its closing zero; the packet's length, or 0 when the frame holds a zero, ends inside a block or
 * would not fit `room`. */
size_t board_io_cobs_decode(const uint8_t *frame, size_t length, uint8_t *packet, size_t room);

typedef void (*board_io_coprocessor_deliver_t)(void *context, const uint8_t *packet, size_t length);

typedef struct {
    uint8_t frame[BOARD_IO_COPROCESSOR_FRAME_MAX];
    size_t filled;
    uint32_t dropped;    /* frames too long or not COBS */
} board_io_coprocessor_reader_t;

/* Bytes as the UART returns them, cut anywhere: each complete, valid, non-empty packet goes to `deliver` once. */
void board_io_coprocessor_feed(board_io_coprocessor_reader_t *reader, const uint8_t *bytes, size_t count,
                               board_io_coprocessor_deliver_t deliver, void *context);

/* A command frame: `type`, then `payload_length` bytes of `payload` (NULL for none). 0 when it does not fit. */
size_t board_io_coprocessor_command(uint8_t type, const void *payload, size_t payload_length, uint8_t *frame, size_t room);

/* A 0xB0-0xB5 packet's type and its float (little-endian, as both chips store it); false for any other packet. */
bool board_io_coprocessor_reading(const uint8_t *packet, size_t length, board_io_coprocessor_type_t *type, float *value);

/* The UART side (board_io_coprocessor_uart.c, CONFIG_BOARD_IO_COPROCESSOR_LINK). */
typedef struct {
    int port;            /* UART number; never the console's */
    int tx, rx;          /* GPIOs, ESP32 side */
    int baud;
} board_io_coprocessor_pins_t;

typedef struct board_io_coprocessor board_io_coprocessor_t;

/* Opens the UART, starts a reader task that hands each packet to `deliver` on that task, and sends POWER_ON. NULL on
 * any failure, logged; a port another driver holds is refused, never taken over. */
board_io_coprocessor_t *board_io_coprocessor_open(const board_io_coprocessor_pins_t *pins,
                                                  board_io_coprocessor_deliver_t deliver, void *context);

/* Sends a command; false when it does not fit or the UART refused it. */
bool board_io_coprocessor_send(board_io_coprocessor_t *link, uint8_t type, const void *payload, size_t payload_length);

/* The reader's dropped-frame count, for health. */
uint32_t board_io_coprocessor_dropped(const board_io_coprocessor_t *link);
