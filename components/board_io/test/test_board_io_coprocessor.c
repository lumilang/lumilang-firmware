/* @req HW-215. The co-processor link's COBS codec, stream reader and packets on the host. Exits with the failure count.
 * cc -Wall -Wextra -Werror -o test_board_io_coprocessor test_board_io_coprocessor.c ../board_io_coprocessor.c -I../include */
#include "board_io_coprocessor.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(condition, ...)                  \
    do {                                       \
        if (!(condition)) {                    \
            failures++;                        \
            printf("FAIL %d: ", __LINE__);     \
            printf(__VA_ARGS__);               \
            printf("\n");                      \
        }                                      \
    } while (0)

/* The published COBS examples (Cheshire and Baker 1999, as the Wikipedia article lists them), closing zero included. */
static void check_vectors(void)
{
    static const struct {
        uint8_t packet[8], frame[10];
        size_t packet_length, frame_length;
    } vectors[] = {
        {{0x00}, {0x01, 0x01, 0x00}, 1, 3},
        {{0x00, 0x00}, {0x01, 0x01, 0x01, 0x00}, 2, 4},
        {{0x00, 0x11, 0x00}, {0x01, 0x02, 0x11, 0x01, 0x00}, 3, 5},
        {{0x11, 0x22, 0x00, 0x33}, {0x03, 0x11, 0x22, 0x02, 0x33, 0x00}, 4, 6},
        {{0x11, 0x22, 0x33, 0x44}, {0x05, 0x11, 0x22, 0x33, 0x44, 0x00}, 4, 6},
        {{0x11, 0x00, 0x00, 0x00}, {0x02, 0x11, 0x01, 0x01, 0x01, 0x00}, 4, 6},
        {{0xA4}, {0x02, 0xA4, 0x00}, 1, 3},
    };
    for (size_t row = 0; row < sizeof vectors / sizeof vectors[0]; row++) {
        uint8_t frame[16], packet[16];
        size_t length = board_io_cobs_encode(vectors[row].packet, vectors[row].packet_length, frame, sizeof frame);
        CHECK(length == vectors[row].frame_length && !memcmp(frame, vectors[row].frame, length), "vector %zu encodes", row);
        size_t back = board_io_cobs_decode(vectors[row].frame, vectors[row].frame_length - 1, packet, sizeof packet);
        CHECK(back == vectors[row].packet_length && !memcmp(packet, vectors[row].packet, back), "vector %zu decodes", row);
    }
}

/* 254 non-zero bytes fill one block: a code 0xFF, then the trailing code 0x01 a block-filling end writes. */
static void check_long_block(void)
{
    uint8_t packet[300], frame[320], back[300];
    for (size_t index = 0; index < sizeof packet; index++) {
        packet[index] = (uint8_t)(index % 255 + 1);
    }
    size_t length = board_io_cobs_encode(packet, 254, frame, sizeof frame);
    CHECK(length == 257 && frame[0] == 0xFF && frame[255] == 0x01 && frame[256] == 0, "254 bytes: %zu", length);
    CHECK(board_io_cobs_decode(frame, length - 1, back, sizeof back) == 254 && !memcmp(back, packet, 254), "254 bytes back");
    length = board_io_cobs_encode(packet, 300, frame, sizeof frame);
    CHECK(length == 303 && frame[0] == 0xFF && frame[255] == 47, "300 bytes: %zu", length);
    CHECK(board_io_cobs_decode(frame, length - 1, back, sizeof back) == 300 && !memcmp(back, packet, 300), "300 bytes back");
    CHECK(!board_io_cobs_encode(packet, 300, frame, 302), "300 bytes refused in 302");
}

/* Every packet of up to 40 bytes from a fixed pseudo-random stream rich in zeros survives encode and decode. */
static void check_round_trips(void)
{
    uint32_t state = 12345;
    for (int trial = 0; trial < 20000; trial++) {
        uint8_t packet[40], frame[48], back[40];
        size_t length = (size_t)(trial % 41);
        for (size_t index = 0; index < length; index++) {
            state = state * 1103515245u + 12345u;
            packet[index] = (state >> 16) % 3 ? (uint8_t)(state >> 8) : 0;
        }
        size_t encoded = board_io_cobs_encode(packet, length, frame, sizeof frame);
        CHECK(encoded == length + 2, "trial %d: %zu bytes encode to %zu", trial, length, encoded);
        CHECK(!memchr(frame, 0, encoded - 1) && frame[encoded - 1] == 0, "trial %d: a zero only at the end", trial);
        size_t decoded = board_io_cobs_decode(frame, encoded - 1, back, sizeof back);
        CHECK(decoded == length && !memcmp(back, packet, length), "trial %d: back", trial);
    }
}

static void check_bad_frames(void)
{
    uint8_t packet[8];
    static const uint8_t zero_inside[] = {0x03, 0x11, 0x00};
    static const uint8_t short_block[] = {0x05, 0x11, 0x22};
    static const uint8_t fits[] = {0x05, 0x11, 0x22, 0x33, 0x44};
    CHECK(!board_io_cobs_decode(zero_inside, sizeof zero_inside, packet, sizeof packet), "a zero inside a block is refused");
    CHECK(!board_io_cobs_decode(short_block, sizeof short_block, packet, sizeof packet), "a block past the end is refused");
    CHECK(board_io_cobs_decode(fits, sizeof fits, packet, 4) == 4, "four bytes fit four");
    CHECK(!board_io_cobs_decode(fits, sizeof fits, packet, 3), "four bytes do not fit three");
    static const uint8_t zero_after[] = {0x02, 0x11, 0x01};
    CHECK(!board_io_cobs_decode(zero_after, sizeof zero_after, packet, 1), "a decoded zero past the room is refused");
}

static struct {
    uint8_t packets[8][BOARD_IO_COPROCESSOR_PACKET_MAX];
    size_t lengths[8];
    int count;
} s_got;

static void collect(void *context, const uint8_t *packet, size_t length)
{
    CHECK(context == &s_got, "the context is passed through");
    if (s_got.count < 8) {
        memcpy(s_got.packets[s_got.count], packet, length);
        s_got.lengths[s_got.count++] = length;
    }
}

/* The stream as the UART hands it over: frames cut at every split, stray zeros, an overlong frame and a broken one. */
static void check_reader(void)
{
    uint8_t stream[128];
    size_t used = 0;
    float carbon_dioxide = 612.5f, temperature = 21.25f;
    uint8_t reading[5] = {BOARD_IO_COPROCESSOR_CO2_PPM};
    memcpy(reading + 1, &carbon_dioxide, 4);
    stream[used++] = 0;
    used += board_io_cobs_encode(reading, sizeof reading, stream + used, sizeof stream - used);
    reading[0] = BOARD_IO_COPROCESSOR_TEMPERATURE;
    memcpy(reading + 1, &temperature, 4);
    used += board_io_cobs_encode(reading, sizeof reading, stream + used, sizeof stream - used);
    for (int index = 0; index < 40; index++) {
        stream[used++] = 0x07;   /* an overlong frame, then its zero */
    }
    stream[used++] = 0;
    stream[used++] = 0x05;       /* a block past its frame's end */
    stream[used++] = 0x11;
    stream[used++] = 0;
    used += board_io_coprocessor_command(BOARD_IO_COPROCESSOR_BEEP_OFF, NULL, 0, stream + used, sizeof stream - used);

    for (size_t split = 0; split <= used; split++) {
        board_io_coprocessor_reader_t reader = {0};
        memset(&s_got, 0, sizeof s_got);
        board_io_coprocessor_feed(&reader, stream, split, collect, &s_got);
        board_io_coprocessor_feed(&reader, stream + split, used - split, collect, &s_got);
        CHECK(s_got.count == 3, "split %zu: %d packets", split, s_got.count);
        CHECK(reader.dropped == 2, "split %zu: %u dropped", split, (unsigned)reader.dropped);
        board_io_coprocessor_type_t type;
        float value;
        CHECK(board_io_coprocessor_reading(s_got.packets[0], s_got.lengths[0], &type, &value) &&
              type == BOARD_IO_COPROCESSOR_CO2_PPM && value == carbon_dioxide, "split %zu: the CO2 reading", split);
        CHECK(board_io_coprocessor_reading(s_got.packets[1], s_got.lengths[1], &type, &value) &&
              type == BOARD_IO_COPROCESSOR_TEMPERATURE && value == temperature, "split %zu: the temperature", split);
        CHECK(s_got.lengths[2] == 1 && s_got.packets[2][0] == BOARD_IO_COPROCESSOR_BEEP_OFF, "split %zu: the command", split);
    }

    board_io_coprocessor_reader_t reader = {0};
    memset(&s_got, 0, sizeof s_got);
    uint8_t longest[BOARD_IO_COPROCESSOR_PACKET_MAX], frame[BOARD_IO_COPROCESSOR_FRAME_MAX + 4];
    memset(longest, 0x5A, sizeof longest);
    size_t length = board_io_cobs_encode(longest, sizeof longest, frame, sizeof frame);
    board_io_coprocessor_feed(&reader, frame, length, collect, &s_got);
    CHECK(length <= BOARD_IO_COPROCESSOR_FRAME_MAX && s_got.count == 1 && s_got.lengths[0] == sizeof longest,
          "the longest packet passes the reader: frame %zu, %d packets", length, s_got.count);
    memset(&s_got, 0, sizeof s_got);
    uint8_t too_long[BOARD_IO_COPROCESSOR_PACKET_MAX + 1];
    memset(too_long, 0x5A, sizeof too_long);
    length = board_io_cobs_encode(too_long, sizeof too_long, frame, sizeof frame);
    board_io_coprocessor_feed(&reader, frame, length, collect, &s_got);
    CHECK(s_got.count == 0 && reader.dropped == 1, "a packet one byte too long is dropped and counted");
}

static void check_packets(void)
{
    uint8_t frame[BOARD_IO_COPROCESSOR_FRAME_MAX];
    static const uint8_t power_on[] = {0x02, 0xA4, 0x00};
    size_t length = board_io_coprocessor_command(BOARD_IO_COPROCESSOR_POWER_ON, NULL, 0, frame, sizeof frame);
    CHECK(length == sizeof power_on && !memcmp(frame, power_on, length), "POWER_ON is 02 A4 00");
    uint32_t interval_ms = 0x00002710;
    static const uint8_t interval[] = {0x04, 0xA0, 0x10, 0x27, 0x01, 0x01, 0x00};
    length = board_io_coprocessor_command(BOARD_IO_COPROCESSOR_COLLECT_INTERVAL, &interval_ms, 4, frame, sizeof frame);
    CHECK(length == sizeof interval && !memcmp(frame, interval, length), "COLLECT_INTERVAL 10000 ms, little-endian");
    uint8_t payload[32] = {0};
    CHECK(board_io_coprocessor_command(0xA0, payload, 31, frame, sizeof frame) == 34, "31 payload bytes fit");
    CHECK(!board_io_coprocessor_command(0xA0, payload, 32, frame, sizeof frame), "32 payload bytes do not");
    CHECK(!board_io_coprocessor_command(0xA0, NULL, 4, frame, sizeof frame), "a payload length without a payload is refused");

    board_io_coprocessor_type_t type;
    float value = 0;
    uint8_t packet[6] = {BOARD_IO_COPROCESSOR_VOC_INDEX, 0x00, 0x00, 0xC8, 0x42, 0x99};
    CHECK(board_io_coprocessor_reading(packet, 5, &type, &value) && type == BOARD_IO_COPROCESSOR_VOC_INDEX && value == 100.0f,
          "0xB5 00 00 C8 42 is a VOC index of 100");
    CHECK(board_io_coprocessor_reading(packet, 6, &type, &value), "a longer reading is read, as the vendor reader does");
    CHECK(!board_io_coprocessor_reading(packet, 4, &type, &value), "a short reading is refused");
    packet[0] = 0xB6;
    CHECK(!board_io_coprocessor_reading(packet, 5, &type, &value), "0xB6 is no reading");
    packet[0] = 0xAF;
    CHECK(!board_io_coprocessor_reading(packet, 5, &type, &value), "0xAF is no reading");
    packet[0] = BOARD_IO_COPROCESSOR_CO2_TEMPERATURE;
    CHECK(board_io_coprocessor_reading(packet, 5, &type, &value) && type == BOARD_IO_COPROCESSOR_CO2_TEMPERATURE, "0xB0 is a reading");
}

int main(void)
{
    check_vectors();
    check_long_block();
    check_round_trips();
    check_bad_frames();
    check_reader();
    check_packets();
    printf("coprocessor: %d failure(s)\n", failures);
    return failures;
}
