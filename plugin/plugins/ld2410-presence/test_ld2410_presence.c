/* @req PLG-185
 *
 * The LD2410 radar's frames, its configuration exchange and the plugin over the real uart and reading capabilities.
 *
 *     python3 plugin/host/harness.py test ld2410-presence
 *
 * Frames are the protocol document's own examples (Hi-Link HLK-LD2410 serial protocol V1.02, sections 2.2 and 2.3). The
 * port is cap_uart over its mock (fake_cap_uart.c) with no loopback, so what the test injects is what the radar said.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_reading.h"
#include "fakes.h"
#include "hostplug.h"
#include "ld2410.h"

bool reading_env_json(char *out, size_t n);   /* the panel's reading.h, which a plugin does not include */

/* 2.3.2: normal target data, a still target. */
static const uint8_t NORMAL[] = {0xF4, 0xF3, 0xF2, 0xF1, 0x0D, 0x00, 0x02, 0xAA, 0x02, 0x51, 0x00, 0x00,
                                 0x00, 0x00, 0x3B, 0x00, 0x00, 0x55, 0x00, 0xF8, 0xF7, 0xF6, 0xF5};
/* 2.3.2: engineering mode, moving and still, with the energy of every gate. */
static const uint8_t ENGINEERING[] = {0xF4, 0xF3, 0xF2, 0xF1, 0x23, 0x00, 0x01, 0xAA, 0x03, 0x1E, 0x00, 0x3C, 0x00, 0x00,
                                      0x39, 0x00, 0x00, 0x08, 0x08, 0x3C, 0x22, 0x05, 0x03, 0x03, 0x04, 0x03, 0x06, 0x05,
                                      0x00, 0x00, 0x39, 0x10, 0x13, 0x06, 0x06, 0x08, 0x04, 0x03, 0x05, 0x55, 0x00, 0xF8,
                                      0xF7, 0xF6, 0xF5};
/* 2.2.4: the read-parameters answer: gates 8 and 8, sensitivities 20 and 25, hold 5 s. */
static const uint8_t READ_ANSWER[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x1C, 0x00, 0x61, 0x01, 0x00, 0x00, 0xAA, 0x08, 0x08, 0x08,
                                   0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x19, 0x19, 0x19, 0x19, 0x19,
                                   0x19, 0x19, 0x19, 0x19, 0x05, 0x00, 0x04, 0x03, 0x02, 0x01};
static const uint8_t OPEN_ANSWER[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x08, 0x00, 0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x40, 0x00,
                                   0x04, 0x03, 0x02, 0x01};
static const uint8_t WRITE_ANSWER[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x04, 0x00, 0x60, 0x01, 0x00, 0x00, 0x04, 0x03, 0x02, 0x01};
static const uint8_t CLOSE_ANSWER[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x04, 0x00, 0xFE, 0x01, 0x00, 0x00, 0x04, 0x03, 0x02, 0x01};
static const uint8_t OPEN_COMMAND[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x04, 0x00, 0xFF, 0x00, 0x01, 0x00, 0x04, 0x03, 0x02, 0x01};
static const uint8_t READ_COMMAND[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x02, 0x00, 0x61, 0x00, 0x04, 0x03, 0x02, 0x01};
static const uint8_t CLOSE_COMMAND[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x02, 0x00, 0xFE, 0x00, 0x04, 0x03, 0x02, 0x01};
/* 2.2.3: gates 8 and 8, hold 5 s. */
static const uint8_t WRITE_COMMAND[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x14, 0x00, 0x60, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01,
                                        0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x00, 0x05, 0x00, 0x00, 0x00, 0x04, 0x03, 0x02, 0x01};

/* Feeds every byte; the last frame's kind, with its target or acknowledgement. */
static ld2410_kind_t feed_all(ld2410_parser_t *parser, const uint8_t *bytes, size_t length, ld2410_target_t *target, ld2410_answer_t *answer)
{
    ld2410_kind_t last = LD2410_NONE;
    for (size_t index = 0; index < length; index++) {
        ld2410_kind_t kind = ld2410_feed(parser, bytes[index], target, answer);
        if (kind != LD2410_NONE) last = kind;
    }
    return last;
}

static ld2410_answer_t answer_of(const uint8_t *bytes, size_t length)
{
    ld2410_parser_t parser = {0};
    ld2410_target_t target;
    ld2410_answer_t answer = {0};
    hp_check(feed_all(&parser, bytes, length, &target, &answer) == LD2410_ANSWER, "an acknowledgement decodes");
    return answer;
}

static void frames_decode_as_the_document_shows(void)
{
    ld2410_parser_t parser = {0};
    ld2410_target_t target = {0};
    ld2410_answer_t answer;
    hp_check(feed_all(&parser, NORMAL, sizeof NORMAL, &target, &answer) == LD2410_TARGET, "a normal report decodes");
    hp_eq_int(target.state, 2, "its state: a still target");
    hp_eq_int(target.moving_centimetres, 0x51, "its moving distance");
    hp_eq_int(target.still_energy, 0x3B, "its still energy");
    hp_eq_int(target.detection_centimetres, 0, "its detection distance");

    hp_check(feed_all(&parser, ENGINEERING, sizeof ENGINEERING, &target, &answer) == LD2410_TARGET,
             "an engineering report decodes too: the target block comes first");
    hp_eq_int(target.state, 3, "its state: moving and still");
    hp_eq_int(target.moving_centimetres, 30, "its moving distance");
    hp_eq_int(target.moving_energy, 60, "its moving energy");

    answer = answer_of(READ_ANSWER, sizeof READ_ANSWER);
    hp_check(answer.word == 0x0061 && answer.ok && answer.has_settings, "the read-parameters answer carries the settings");
    hp_check(answer.settings.moving_gate == 8 && answer.settings.still_gate == 8 && answer.settings.hold_seconds == 5,
             "gates 8 and 8, hold 5 s, as the document's example");
}

static void the_parser_resynchronises_after_garbage(void)
{
    ld2410_parser_t parser = {0};
    ld2410_target_t target = {0};
    ld2410_answer_t answer;
    uint8_t stream[4 + sizeof NORMAL] = {0x00, 0xF4, 0xF3, 0x13};   /* a header cut short, then a whole frame */
    memcpy(stream + 4, NORMAL, sizeof NORMAL);
    hp_check(feed_all(&parser, stream, sizeof stream, &target, &answer) == LD2410_TARGET, "garbage before a frame is skipped");

    uint8_t bad_tail[sizeof NORMAL];
    memcpy(bad_tail, NORMAL, sizeof NORMAL);
    bad_tail[sizeof bad_tail - 1] = 0x00;
    hp_check(feed_all(&parser, bad_tail, sizeof bad_tail, &target, &answer) == LD2410_NONE, "a frame with a wrong tail is dropped");
    hp_check(feed_all(&parser, NORMAL, sizeof NORMAL, &target, &answer) == LD2410_TARGET, "and the next one decodes");

    const uint8_t too_long[] = {0xF4, 0xF3, 0xF2, 0xF1, 0xFF, 0x00};
    hp_check(feed_all(&parser, too_long, sizeof too_long, &target, &answer) == LD2410_NONE, "a length past the buffer is dropped");
    hp_check(feed_all(&parser, NORMAL, sizeof NORMAL, &target, &answer) == LD2410_TARGET, "without swallowing the next frame");

    hp_check(feed_all(&parser, OPEN_COMMAND, sizeof OPEN_COMMAND, &target, &answer) == LD2410_NONE,
             "a command, not an answer, is no acknowledgement");
}

static bool same(const uint8_t *got, size_t got_length, const uint8_t *want, size_t want_length)
{
    return got_length == want_length && !memcmp(got, want, want_length);
}

static void settings_are_written_only_when_they_differ(void)
{
    uint8_t out[LD2410_COMMAND_MAX];
    ld2410_setup_t setup = {0};
    const ld2410_settings_t stored = {8, 8, 5}, other = {6, 4, 30};
    ld2410_answer_t open = answer_of(OPEN_ANSWER, sizeof OPEN_ANSWER), read = answer_of(READ_ANSWER, sizeof READ_ANSWER);
    ld2410_answer_t write = answer_of(WRITE_ANSWER, sizeof WRITE_ANSWER), close = answer_of(CLOSE_ANSWER, sizeof CLOSE_ANSWER);

    size_t length = ld2410_setup_begin(&setup, &stored, 0, out, sizeof out);
    hp_check(same(out, length, OPEN_COMMAND, sizeof OPEN_COMMAND), "an exchange opens configuration mode first");
    hp_eq_int((long) ld2410_setup_begin(&setup, &stored, 0, out, sizeof out), 0, "a second exchange waits for the first");
    length = ld2410_setup_next(&setup, &open, 10, out, sizeof out);
    hp_check(same(out, length, READ_COMMAND, sizeof READ_COMMAND), "then reads what the radar stores");
    length = ld2410_setup_next(&setup, &read, 20, out, sizeof out);
    hp_check(same(out, length, CLOSE_COMMAND, sizeof CLOSE_COMMAND), "the same settings: it closes without writing");
    ld2410_setup_next(&setup, &close, 30, out, sizeof out);
    hp_check(setup.result == LD2410_SETUP_UNCHANGED && !ld2410_setup_busy(&setup), "and says nothing was written");

    ld2410_setup_begin(&setup, &other, 100, out, sizeof out);
    ld2410_setup_next(&setup, &open, 110, out, sizeof out);
    length = ld2410_setup_next(&setup, &read, 120, out, sizeof out);
    hp_check(length == sizeof WRITE_COMMAND && out[6] == 0x60 && out[10] == 6 && out[16] == 4 && out[22] == 30,
             "other settings: it writes the gates and the hold");
    hp_eq_int((long) ld2410_setup_next(&setup, &read, 130, out, sizeof out), 0, "a stray answer to an earlier step is ignored");
    length = ld2410_setup_next(&setup, &write, 140, out, sizeof out);
    hp_check(same(out, length, CLOSE_COMMAND, sizeof CLOSE_COMMAND), "then closes");
    ld2410_setup_next(&setup, &close, 150, out, sizeof out);
    hp_check(setup.result == LD2410_SETUP_WRITTEN && setup.have.hold_seconds == 30, "and says it wrote them");

    setup = (ld2410_setup_t) {0};
    ld2410_setup_begin(&setup, &stored, 0, out, sizeof out);
    ld2410_setup_next(&setup, &open, 0, out, sizeof out);
    hp_eq_int((long) ld2410_setup_next(&setup, NULL, LD2410_REPLY_MS - 1, out, sizeof out), 0, "an answer may take its time");
    length = ld2410_setup_next(&setup, NULL, LD2410_REPLY_MS, out, sizeof out);
    hp_check(same(out, length, CLOSE_COMMAND, sizeof CLOSE_COMMAND), "no answer in time: it closes configuration mode");
    ld2410_setup_next(&setup, NULL, 3 * LD2410_REPLY_MS, out, sizeof out);
    hp_check(setup.result == LD2410_SETUP_FAILED && !ld2410_setup_busy(&setup), "and fails, even when the close goes unanswered");

    ld2410_answer_t refused = open;
    refused.ok = false;
    ld2410_setup_begin(&setup, &other, 0, out, sizeof out);
    length = ld2410_setup_next(&setup, &refused, 5, out, sizeof out);
    hp_check(same(out, length, CLOSE_COMMAND, sizeof CLOSE_COMMAND), "a refused step closes too");
    ld2410_setup_next(&setup, &close, 6, out, sizeof out);
    hp_check(setup.result == LD2410_SETUP_FAILED, "and the exchange fails");

    const ld2410_settings_t too_far = {9, 8, 5};
    hp_eq_int((long) ld2410_setup_begin(&setup, &too_far, 0, out, sizeof out), 0, "a gate past 8 is never sent");
    hp_eq_int((long) ld2410_setup_begin(&setup, NULL, 0, out, sizeof out), sizeof OPEN_COMMAND, "a read alone opens as well");
    ld2410_setup_next(&setup, &open, 1, out, sizeof out);
    length = ld2410_setup_next(&setup, &read, 2, out, sizeof out);
    hp_check(same(out, length, CLOSE_COMMAND, sizeof CLOSE_COMMAND), "and closes once it has read");
}

static const char *env(void)
{
    static char out[256];
    out[0] = '\0';
    return reading_env_json(out, sizeof out) ? out : "(none)";
}

static void tick_for(int milliseconds)
{
    for (int elapsed = 0; elapsed < milliseconds; elapsed += 100) {
        hp_advance_ms(100);
        hp_tick();
    }
}

static const char *say(const char *line)
{
    hp_capture();
    fake_control_feed(line);
    static char reply[256];
    char *captured = hp_uncapture();
    snprintf(reply, sizeof reply, "%s", captured ? captured : "");
    free(captured);
    return reply;
}

static void a_radar_on_the_port_reaches_the_server(void)
{
    fake_reset_all();
    fake_uart_expose(1, 128, false);
    hp_eq_int(hp_boot(), 0, "the plugin starts");
    hp_eq_int((long) fake_uart_baud(), 256000, "the port opens at the radar's 256000 baud");

    uint8_t near[sizeof NORMAL];
    memcpy(near, NORMAL, sizeof near);
    near[8] = 1;                       /* a moving target */
    near[15] = 0x2C, near[16] = 0x01;  /* detected at 300 cm */
    fake_uart_inject(near, sizeof near);
    tick_for(100);
    hp_eq_str(env(), "{\"presence\":true,\"distance_cm\":300}", "someone moving 3 m away: presence and distance");

    uint8_t nobody[sizeof NORMAL];
    memcpy(nobody, NORMAL, sizeof nobody);
    nobody[8] = 0;
    fake_uart_inject(nobody, sizeof nobody);
    tick_for(100);
    hp_eq_str(env(), "{\"presence\":false}", "nobody: presence false and no distance");

    tick_for(3100);
    hp_eq_str(env(), "{}", "a silent radar's readings are dropped, so the server does not keep a stale presence");

    hp_check(strstr(say("RADAR"), "\"port\":\"ok\",\"frames\":2,\"reporting\":false") != NULL,
             "RADAR reports the port, the frames seen and that the radar went silent");
    hp_check(strstr(say("RADAR SET 9 8 5"), "@@ERR RADAR wants") != NULL, "a gate past 8 is refused");
    hp_check(strstr(say("RADAR SET 8 8 5 x"), "@@ERR RADAR wants") != NULL, "so is a trailing word");
    hp_check(strstr(say("RADAR SET 8 8 5"), "@@OK RADAR SET") != NULL, "settings in range are taken");
    hp_check(strstr(say("RADAR READ"), "@@ERR RADAR busy") != NULL, "one exchange at a time");
    tick_for(100);
    fake_uart_inject(OPEN_ANSWER, sizeof OPEN_ANSWER);
    tick_for(100);
    fake_uart_inject(READ_ANSWER, sizeof READ_ANSWER);
    tick_for(100);
    fake_uart_inject(CLOSE_ANSWER, sizeof CLOSE_ANSWER);
    tick_for(100);
    const char *status = say("RADAR");
    hp_check(strstr(status, "\"setup\":\"unchanged\"") && strstr(status, "\"hold_s\":5"),
             "the radar already stores them: nothing is written, and RADAR shows what it holds: %s", status);
}

int main(void)
{
    frames_decode_as_the_document_shows();
    the_parser_resynchronises_after_garbage();
    settings_are_written_only_when_they_differ();
    a_radar_on_the_port_reaches_the_server();
    return hp_done("ld2410-presence");
}
