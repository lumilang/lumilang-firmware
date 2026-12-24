/* @req PLG-185. The LD2410's frames and its configuration exchange, from Hi-Link's protocol V1.02 (tables 2 to 5, 11). */
#include "ld2410.h"

#include <string.h>

static const uint8_t REPORT_HEADER[4] = {0xF4, 0xF3, 0xF2, 0xF1};
static const uint8_t REPORT_TAIL[4] = {0xF8, 0xF7, 0xF6, 0xF5};
static const uint8_t COMMAND_HEADER[4] = {0xFD, 0xFC, 0xFB, 0xFA};   /* a command and its acknowledgement alike */
static const uint8_t COMMAND_TAIL[4] = {0x04, 0x03, 0x02, 0x01};
#define FRAME_OVERHEAD 10u   /* header, length, tail */
#define ANSWER_BIT 0x0100u

enum { STEP_NONE, STEP_OPEN, STEP_READ, STEP_WRITE, STEP_CLOSE };
/* The command word each step waits to see acknowledged. */
static const uint16_t STEP_WORD[] = {0, 0x00FF, 0x0061, 0x0060, 0x00FE};

static uint16_t little16(const uint8_t *bytes) { return (uint16_t) (bytes[0] | bytes[1] << 8); }

static bool decode_target(const uint8_t *data, size_t length, ld2410_target_t *target)
{
    /* type (1 engineering, 2 normal), 0xAA, the target block, then 0x55 0x00 after any engineering data */
    if (length < 13 || (data[0] != 1 && data[0] != 2) || data[1] != 0xAA || data[length - 2] != 0x55) return false;
    target->state = data[2] & 3u;
    target->moving_centimetres = little16(data + 3);
    target->moving_energy = data[5];
    target->still_centimetres = little16(data + 6);
    target->still_energy = data[8];
    target->detection_centimetres = little16(data + 9);
    return true;
}

static bool decode_answer(const uint8_t *data, size_t length, ld2410_answer_t *answer)
{
    if (length < 4 || !(little16(data) & ANSWER_BIT)) return false;   /* a command echoed back, not an answer */
    memset(answer, 0, sizeof *answer);
    answer->word = little16(data) & (uint16_t) ~ANSWER_BIT;
    answer->ok = little16(data + 2) == 0;
    if (answer->word == 0x0061 && answer->ok && length >= 8 && data[4] == 0xAA) {
        /* 0xAA, gate count N, moving gate, still gate, N + 1 moving and N + 1 still sensitivities, the hold */
        size_t hold_at = 8 + 2 * ((size_t) data[5] + 1);
        if (length >= hold_at + 2) {
            answer->has_settings = true;
            answer->settings = (ld2410_settings_t) {data[6], data[7], little16(data + hold_at)};
        }
    }
    return true;
}

/* A byte of a header: kept when it continues one, else the search starts again, with this byte if it can begin one. */
static void header_byte(ld2410_parser_t *parser, uint8_t byte)
{
    uint8_t first = parser->length ? parser->frame[0] : byte;
    const uint8_t *header = first == COMMAND_HEADER[0] ? COMMAND_HEADER : REPORT_HEADER;
    if (byte != header[parser->length]) {
        parser->length = 0;
        if (byte != REPORT_HEADER[0] && byte != COMMAND_HEADER[0]) return;
    }
    parser->frame[parser->length++] = byte;
}

ld2410_kind_t ld2410_feed(ld2410_parser_t *parser, uint8_t byte, ld2410_target_t *target, ld2410_answer_t *answer)
{
    if (parser->length < sizeof REPORT_HEADER) {
        header_byte(parser, byte);
        return LD2410_NONE;
    }
    parser->frame[parser->length++] = byte;
    if (parser->length < 6) return LD2410_NONE;
    size_t data_length = little16(parser->frame + 4), total = data_length + FRAME_OVERHEAD;
    if (total > LD2410_FRAME_MAX) {
        parser->length = 0;
        return LD2410_NONE;
    }
    if (parser->length < total) return LD2410_NONE;
    parser->length = 0;
    bool report = parser->frame[0] == REPORT_HEADER[0];
    if (memcmp(parser->frame + total - 4, report ? REPORT_TAIL : COMMAND_TAIL, 4) != 0) return LD2410_NONE;
    if (report) return decode_target(parser->frame + 6, data_length, target) ? LD2410_TARGET : LD2410_NONE;
    return decode_answer(parser->frame + 6, data_length, answer) ? LD2410_ANSWER : LD2410_NONE;
}

bool ld2410_settings_valid(const ld2410_settings_t *settings)
{
    return settings && settings->moving_gate >= LD2410_GATE_MIN && settings->moving_gate <= LD2410_GATE_MAX &&
           settings->still_gate >= LD2410_GATE_MIN && settings->still_gate <= LD2410_GATE_MAX;
}

/* One command frame: header, length, word, value, tail; its size, or 0 when `room` is short. */
static size_t command(uint8_t *out, size_t room, uint16_t word, const uint8_t *value, size_t value_length)
{
    size_t total = FRAME_OVERHEAD + 2 + value_length;
    if (total > room) return 0;
    memcpy(out, COMMAND_HEADER, 4);
    out[4] = (uint8_t) (2 + value_length);
    out[5] = 0;
    out[6] = (uint8_t) word;
    out[7] = (uint8_t) (word >> 8);
    if (value_length) memcpy(out + 8, value, value_length);
    memcpy(out + 8 + value_length, COMMAND_TAIL, 4);
    return total;
}

static size_t send_step(ld2410_setup_t *setup, uint8_t step, int64_t now_ms, uint8_t *out, size_t room)
{
    static const uint8_t OPEN_VALUE[2] = {0x01, 0x00};
    setup->step = step;
    setup->sent_ms = now_ms;
    if (step == STEP_OPEN) return command(out, room, STEP_WORD[step], OPEN_VALUE, sizeof OPEN_VALUE);
    if (step != STEP_WRITE) return command(out, room, STEP_WORD[step], NULL, 0);
    /* three parameter words (0 moving gate, 1 still gate, 2 hold), each with a 4-byte value */
    const uint32_t values[3] = {setup->want.moving_gate, setup->want.still_gate, setup->want.hold_seconds};
    uint8_t value[18];
    for (size_t parameter = 0; parameter < 3; parameter++) {
        uint8_t *at = value + 6 * parameter;
        at[0] = (uint8_t) parameter;
        at[1] = 0;
        for (size_t place = 0; place < 4; place++) at[2 + place] = (uint8_t) (values[parameter] >> (8 * place));
    }
    return command(out, room, STEP_WORD[step], value, sizeof value);
}

static size_t close_as(ld2410_setup_t *setup, ld2410_result_t result, int64_t now_ms, uint8_t *out, size_t room)
{
    setup->closing_as = result;
    return send_step(setup, STEP_CLOSE, now_ms, out, room);
}

bool ld2410_setup_busy(const ld2410_setup_t *setup) { return setup->step != STEP_NONE; }

size_t ld2410_setup_begin(ld2410_setup_t *setup, const ld2410_settings_t *want, int64_t now_ms, uint8_t *out, size_t room)
{
    if (ld2410_setup_busy(setup) || (want && !ld2410_settings_valid(want))) return 0;
    setup->writing = want != NULL;
    if (want) setup->want = *want;
    setup->result = LD2410_SETUP_BUSY;
    return send_step(setup, STEP_OPEN, now_ms, out, room);
}

/* No answer yet: past the wait, the exchange closes as failed, and a close left unanswered ends it. */
static size_t waited(ld2410_setup_t *setup, int64_t now_ms, uint8_t *out, size_t room)
{
    if (now_ms - setup->sent_ms < LD2410_REPLY_MS) return 0;
    if (setup->step != STEP_CLOSE) return close_as(setup, LD2410_SETUP_FAILED, now_ms, out, room);
    setup->step = STEP_NONE;
    setup->result = LD2410_SETUP_FAILED;
    return 0;
}

/* The radar said what it stores: close when only reading or when it holds what was asked, else write. */
static size_t after_read(ld2410_setup_t *setup, const ld2410_answer_t *answer, int64_t now_ms, uint8_t *out, size_t room)
{
    if (!answer->has_settings) return close_as(setup, LD2410_SETUP_FAILED, now_ms, out, room);
    setup->have = answer->settings;
    setup->have_known = true;
    if (!setup->writing) return close_as(setup, LD2410_SETUP_READ, now_ms, out, room);
    const ld2410_settings_t *have = &setup->have, *want = &setup->want;
    if (have->moving_gate == want->moving_gate && have->still_gate == want->still_gate && have->hold_seconds == want->hold_seconds) {
        return close_as(setup, LD2410_SETUP_UNCHANGED, now_ms, out, room);
    }
    return send_step(setup, STEP_WRITE, now_ms, out, room);
}

size_t ld2410_setup_next(ld2410_setup_t *setup, const ld2410_answer_t *answer, int64_t now_ms, uint8_t *out, size_t room)
{
    if (!ld2410_setup_busy(setup)) return 0;
    if (!answer) return waited(setup, now_ms, out, room);
    if (answer->word != STEP_WORD[setup->step]) return 0;   /* a late answer to an earlier exchange */
    if (setup->step == STEP_CLOSE) {
        setup->step = STEP_NONE;
        setup->result = answer->ok ? setup->closing_as : LD2410_SETUP_FAILED;
        return 0;
    }
    if (!answer->ok) return close_as(setup, LD2410_SETUP_FAILED, now_ms, out, room);
    if (setup->step == STEP_OPEN) return send_step(setup, STEP_READ, now_ms, out, room);
    if (setup->step == STEP_WRITE) {
        setup->have = setup->want;
        return close_as(setup, LD2410_SETUP_WRITTEN, now_ms, out, room);
    }
    return after_read(setup, answer, now_ms, out, room);
}
