/* @req HW-215. See board_io_coprocessor.h: COBS frames, the stream reader and the packets, with no ESP-IDF in it. */
#include "board_io_coprocessor.h"

#include <string.h>

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "a reading's float is copied as stored: both chips are little-endian");
_Static_assert(sizeof(float) == 4, "a reading carries a 4-byte float");
/* A frame cut at a full buffer is dropped by its decode: a frame of n bytes below 254 decodes to n - 1, past the packet's room. */
_Static_assert(sizeof(((board_io_coprocessor_reader_t *)0)->frame) == BOARD_IO_COPROCESSOR_PACKET_MAX + 2 &&
               BOARD_IO_COPROCESSOR_PACKET_MAX < 254, "the reader's buffer is one byte past the longest frame");

size_t board_io_cobs_encode(const uint8_t *packet, size_t length, uint8_t *frame, size_t room)
{
    if (length + length / 254 + 2 > room) {
        return 0;
    }
    size_t code_at = 0, out = 1;
    uint8_t code = 1;
    for (size_t index = 0; index < length; index++) {
        if (packet[index]) {
            frame[out++] = packet[index];
            code++;
        }
        if (!packet[index] || code == 0xFF) {
            frame[code_at] = code;
            code_at = out++;
            code = 1;
        }
    }
    frame[code_at] = code;
    frame[out++] = 0;
    return out;
}

size_t board_io_cobs_decode(const uint8_t *frame, size_t length, uint8_t *packet, size_t room)
{
    size_t in = 0, out = 0;
    while (in < length) {
        uint8_t code = frame[in++];
        if (!code || in + code - 1 > length) {
            return 0;
        }
        for (uint8_t step = 1; step < code; step++) {
            if (!frame[in] || out == room) {
                return 0;
            }
            packet[out++] = frame[in++];
        }
        if (code != 0xFF && in < length) {
            if (out == room) {
                return 0;
            }
            packet[out++] = 0;
        }
    }
    return out;
}

void board_io_coprocessor_feed(board_io_coprocessor_reader_t *reader, const uint8_t *bytes, size_t count,
                               board_io_coprocessor_deliver_t deliver, void *context)
{
    for (size_t index = 0; index < count; index++) {
        if (bytes[index]) {
            if (reader->filled < sizeof reader->frame) {
                reader->frame[reader->filled++] = bytes[index];
            }
            continue;
        }
        uint8_t packet[BOARD_IO_COPROCESSOR_PACKET_MAX];
        size_t decoded = board_io_cobs_decode(reader->frame, reader->filled, packet, sizeof packet);
        if (decoded) {
            deliver(context, packet, decoded);
        } else if (reader->filled) {
            reader->dropped++;
        }
        reader->filled = 0;
    }
}

size_t board_io_coprocessor_command(uint8_t type, const void *payload, size_t payload_length, uint8_t *frame, size_t room)
{
    uint8_t packet[BOARD_IO_COPROCESSOR_PACKET_MAX] = {type};
    if (payload_length >= sizeof packet || (payload_length && !payload)) {
        return 0;
    }
    if (payload_length) {
        memcpy(packet + 1, payload, payload_length);
    }
    return board_io_cobs_encode(packet, payload_length + 1, frame, room);
}

bool board_io_coprocessor_reading(const uint8_t *packet, size_t length, board_io_coprocessor_type_t *type, float *value)
{
    if (length < 1 + sizeof *value || packet[0] < BOARD_IO_COPROCESSOR_CO2_TEMPERATURE || packet[0] > BOARD_IO_COPROCESSOR_VOC_INDEX) {
        return false;
    }
    *type = (board_io_coprocessor_type_t)packet[0];
    memcpy(value, packet + 1, sizeof *value);
    return true;
}
