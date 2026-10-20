/* @req AUD-1. The portable half: board row, id lookup, line grammar, tone, chime, TDM pick, 48 to 16 kHz. Host tier only. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_audio_config.h"
#include "board_audio_samples.h"
#include "test_board_audio.h"

int failures;

static void id_cases(void)
{
    const board_audio_wiring_t *row = board_audio_for_board("m5stack-tab5");
    CHECK(row, "the Tab5 has a row");
    CHECK(board_audio_for_board("M5Stack_Tab5") == row, "case and _ against - do not count");
    CHECK(board_audio_for_board("m5stack_tab5") == row, "_ against - does not count");
    CHECK(!board_audio_for_board("m5stack-tab5-mini"), "a longer id is another board");
    CHECK(!board_audio_for_board("m5stack-tab"), "a shorter id is another board");
    CHECK(!board_audio_for_board(NULL) && !board_audio_for_board(""), "no id, no row");
    char long_id[400];
    memset(long_id, 'a', sizeof long_id - 1);
    long_id[sizeof long_id - 1] = '\0';
    CHECK(!board_audio_for_board(long_id), "an id of any length is safe");
}

static void row_cases(void)
{
    const board_audio_wiring_t *row = board_audio_for_board("m5stack-tab5");
    if (!row) {
        return;
    }
    CHECK(!strcmp(row->codec, "es8388") && row->codec_address == 0x10, "the codec");
    CHECK(!strcmp(row->microphone, "es7210") && row->microphone_address == 0x40, "the ADC");
    CHECK(row->i2s[0] == 30 && row->i2s[1] == 27 && row->i2s[2] == 29 && row->i2s[3] == 26 && row->i2s[4] == 28, "I2S pins MCLK BCLK LRCLK DOUT DIN");
    CHECK(row->i2c[0] == 31 && row->i2c[1] == 32, "I2C pins");
    CHECK(row->amplifier_expander_address == 0x43 && row->amplifier_pin == 1 && row->amplifier_level == 1, "amplifier enable on the first expander P1");
    CHECK(row->microphone_slots == 4 && row->slot_left == 0 && row->slot_reference == 1 && row->slot_right == 2 && row->slot_headset == 3, "slot order");
}

static void line_cases(void)
{
    board_audio_wiring_t wiring;
    char reason[BOARD_AUDIO_REASON_MAX];
    const char *tab5 = "acodec=es8388@0x10 amic=es7210@0x40/4 amicmap=0,2,1,3 abus=31,32 ai2s=30,27,29,26,28 aamp=0x43:1:1 arate=16000";
    const board_audio_wiring_t *row = board_audio_for_board("m5stack-tab5");
    CHECK(board_audio_line_parse(tab5, &wiring, reason, sizeof reason) == 0, "the Tab5's line is accepted");
    CHECK(row && !memcmp(&wiring, row, sizeof wiring) && !wiring.allowed_at_start, "the line and the row say the same, microphones off");
    char allowed_line[256];
    snprintf(allowed_line, sizeof allowed_line, "%s aon=1", tab5);
    CHECK(board_audio_line_parse(allowed_line, &wiring, reason, sizeof reason) == 0 && wiring.allowed_at_start, "aon=1 turns microphones on at start");
    snprintf(allowed_line, sizeof allowed_line, "%s aon=0", tab5);
    CHECK(board_audio_line_parse(allowed_line, &wiring, reason, sizeof reason) == 0 && !wiring.allowed_at_start, "aon=0 keeps them off");
    CHECK(board_audio_line_parse("acodec=ES8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aampg=53:0", &wiring, reason, sizeof reason) == 0 && !strcmp(wiring.codec, "es8388")
          && wiring.amplifier_expander_address == 0 && wiring.amplifier_pin == 53 && wiring.amplifier_level == 0 && wiring.rate_hz == 16000, "a GPIO amplifier, codec only, case folded");
    static const char *const REFUSED[] = {
        "", "acodec=es8388@0x10", "abus=31,32 ai2s=30,27,29,26,28",                                               /* nothing to drive, no bus, no codec */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 acodec=es8388@0x10",                                   /* a key twice */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 anything=1",                                           /* an unknown key */
        "acodec=es8388@0x07 abus=31,32 ai2s=30,27,29,26,28", "acodec=es8388@0x78 abus=31,32 ai2s=30,27,29,26,28", /* address range */
        "acodec=es8388 abus=31,32 ai2s=30,27,29,26,28", "acodec=@0x10 abus=31,32 ai2s=30,27,29,26,28",
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,55", "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26",     /* GPIO 55, four pins */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,31,26,28",                                                      /* GPIO 31 twice */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aamp=0x43:1:1 aampg=5:1",                              /* two amplifier switches */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aamp=0x43:16:1",                                       /* expander pin 16 */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 arate=7999", "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 arate=16000x",
        "amic=es7210@0x40/4 amicmap=0,1,1,3 abus=31,32 ai2s=30,27,29,26,28",                                       /* a slot twice */
        "amic=es7210@0x40/2 amicmap=0,2,-1,-1 abus=31,32 ai2s=30,27,29,26,28",                                     /* a slot beyond the frame */
        "amic=es7210@0x40/4 amicmap=-1,1,-1,-1 abus=31,32 ai2s=30,27,29,26,28",                                    /* no left microphone */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 =1",
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aon=2", "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aon=",
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aleft=1",                                              /* a key that was removed */
    };
    for (size_t row_index = 0; row_index < sizeof REFUSED / sizeof REFUSED[0]; row_index++) {
        char what[160];
        snprintf(what, sizeof what, "refused: \"%s\"", REFUSED[row_index]);
        reason[0] = '\0';
        CHECK(board_audio_line_parse(REFUSED[row_index], &wiring, reason, sizeof reason) == -1 && reason[0], what);
    }
    char over[400];
    memset(over, 'a', sizeof over - 1);
    over[sizeof over - 1] = '\0';
    CHECK(board_audio_line_parse(over, &wiring, reason, sizeof reason) == -1, "a line over 255 characters is refused");
}

static int zero_crossings(const int16_t *samples, size_t count)
{
    int crossings = 0;
    for (size_t at = 1; at < count; at++) {
        crossings += (samples[at - 1] < 0) != (samples[at] < 0);
    }
    return crossings;
}

static void tone_cases(void)
{
    enum { RATE = 16000, MS = 500, TOTAL = RATE * MS / 1000 };
    static int16_t tone[TOTAL + 100];
    board_audio_tone_fill(tone, 0, TOTAL + 100, TOTAL, RATE, 1000, 20000);
    int peak = 0;
    for (size_t at = 0; at < TOTAL; at++) {
        peak = abs(tone[at]) > peak ? abs(tone[at]) : peak;
    }
    CHECK(peak > 19800 && peak <= 20000, "the peak is the amplitude asked");
    CHECK(tone[0] == 0 && abs(tone[1]) < 2500 && abs(tone[TOTAL - 1]) < 2500, "it fades in and out, no click");
    for (size_t at = TOTAL; at < TOTAL + 100; at++) {
        CHECK(tone[at] == 0, "silence after the end");
    }
    int crossings = zero_crossings(tone + 200, TOTAL - 400);
    CHECK(crossings > 2 * 1000 * (TOTAL - 400) / RATE - 4 && crossings < 2 * 1000 * (TOTAL - 400) / RATE + 4, "1000 Hz");
    static int16_t pieces[TOTAL];
    for (size_t at = 0; at < TOTAL; at += 333) {
        board_audio_tone_fill(pieces + at, at, TOTAL - at < 333 ? TOTAL - at : 333, TOTAL, RATE, 1000, 20000);
    }
    CHECK(!memcmp(pieces, tone, sizeof pieces), "filled in pieces it is the same tone");
    board_audio_tone_fill(tone, 0, 16, 16, RATE, 440, 32767);
    CHECK(abs(tone[8]) <= 32767, "a tone shorter than its fades is safe");
}

static void chime_cases(void)
{
    enum { RATE = 16000 };
    size_t total = board_audio_chime_length(RATE);
    CHECK(total == 9600, "0.6 s at 16 kHz");
    int16_t *chime = calloc(total + 50, sizeof *chime);
    board_audio_chime_fill(chime, 0, total + 50, RATE);
    int peak = 0;
    long early = 0, late = 0;
    for (size_t at = 0; at < total; at++) {
        peak = abs(chime[at]) > peak ? abs(chime[at]) : peak;
        early += at < total / 4 ? abs(chime[at]) : 0;
        late += at >= total * 3 / 4 ? abs(chime[at]) : 0;
    }
    CHECK(peak > 8000 && peak < 0.62 * 32768, "audible and under 62 % of full scale");
    CHECK(early > 4 * late, "it decays");
    CHECK(chime[0] == 0 && abs(chime[total - 1]) < 400 && chime[total] == 0 && chime[total + 49] == 0, "silent at both ends");
    free(chime);
}

static void mix_cases(void)
{
    const int16_t frames[] = {100, 200, 300, 400, -100, -200, -300, -401};
    int16_t mono[2];
    board_audio_tdm_mix(frames, 2, 4, 0, 2, mono);
    CHECK(mono[0] == 200 && mono[1] == -200, "the mean of slots 0 and 2");
    board_audio_tdm_mix(frames, 2, 4, 3, -1, mono);
    CHECK(mono[0] == 400 && mono[1] == -401, "one slot alone");
    int16_t stereo[6] = {1, 2, 3};
    board_audio_to_stereo(stereo, 3, stereo);
    CHECK(stereo[0] == 1 && stereo[1] == 1 && stereo[2] == 2 && stereo[3] == 2 && stereo[4] == 3 && stereo[5] == 3, "mono to stereo in place");
}

/* The level of a sine at `hz` (48 kHz in) after the downsampler, against what went in, in dB, over the settled half. */
static double downsampled_gain_decibels(unsigned hz, size_t split)
{
    enum { COUNT = 48000 };
    static int16_t in[COUNT], out[COUNT / 3 + 4];
    for (size_t at = 0; at < COUNT; at++) {
        in[at] = (int16_t) (10000.0 * sin(2.0 * M_PI * hz * (double) at / 48000.0));
    }
    board_audio_downsampler_t downsampler;
    board_audio_downsampler_reset(&downsampler);
    size_t made = 0;
    for (size_t at = 0; at < COUNT; at += split) {
        made += board_audio_downsample_three(&downsampler, in + at, COUNT - at < split ? COUNT - at : split, out + made);
    }
    CHECK(made == COUNT / 3, "a third as many samples");
    double square = 0;
    for (size_t at = made / 2; at < made; at++) {
        square += (double) out[at] * out[at];
    }
    return 20.0 * log10(sqrt(square / (double) (made - made / 2)) / (10000.0 / sqrt(2.0)) + 1e-12);
}

static void downsampler_cases(void)
{
    double pass = downsampled_gain_decibels(1000, 4800), stop = downsampled_gain_decibels(12000, 4800), chunked = downsampled_gain_decibels(1000, 7);
    CHECK(fabs(pass) < 0.5, "1 kHz passes at unity");
    CHECK(fabs(downsampled_gain_decibels(5000, 4800)) < 1.5, "5 kHz passes");
    CHECK(stop < -35.0, "12 kHz, which would alias to 4 kHz, is down 35 dB");
    CHECK(fabs(chunked - pass) < 0.01, "the same however the input is cut");
}

static void privacy_cases(void)
{
    const board_audio_privacy_saved_t on = {.allowed = true, .muted = false}, muted = {.allowed = true, .muted = true}, off = {0};
    board_audio_privacy_saved_t chosen = board_audio_privacy_initial(BOARD_AUDIO_PRIVACY_STORED, muted, false);
    CHECK(chosen.allowed && chosen.muted, "a stored choice wins over the setup line");
    chosen = board_audio_privacy_initial(BOARD_AUDIO_PRIVACY_NOTHING_STORED, muted, true);
    CHECK(chosen.allowed && !chosen.muted, "with nothing stored the setup line decides, unmuted");
    chosen = board_audio_privacy_initial(BOARD_AUDIO_PRIVACY_NOTHING_STORED, on, false);
    CHECK(!chosen.allowed, "with nothing stored and no setup key the microphones are off");
    chosen = board_audio_privacy_initial(BOARD_AUDIO_PRIVACY_UNREADABLE, on, true);
    CHECK(!chosen.allowed && chosen.muted, "what cannot be read fails closed");
    CHECK(board_audio_privacy_state_of(off, true) == BOARD_AUDIO_PRIVACY_OFF && board_audio_privacy_state_of(muted, true) == BOARD_AUDIO_PRIVACY_MUTED
          && board_audio_privacy_state_of(on, true) == BOARD_AUDIO_PRIVACY_LISTENING && board_audio_privacy_state_of(on, false) == BOARD_AUDIO_PRIVACY_IDLE,
          "the state the sign shows");
    CHECK(!strcmp(board_audio_privacy_state_name(BOARD_AUDIO_PRIVACY_LISTENING), "listening") && !strcmp(board_audio_privacy_state_name(BOARD_AUDIO_PRIVACY_OFF), "off")
          && !strcmp(board_audio_privacy_state_name(BOARD_AUDIO_PRIVACY_MUTED), "muted") && !strcmp(board_audio_privacy_state_name(BOARD_AUDIO_PRIVACY_IDLE), "idle")
          && !strcmp(board_audio_privacy_state_name((board_audio_privacy_state_t) 9), "off"), "the retained payload");
    CHECK(!board_audio_privacy_event_allowed(BOARD_AUDIO_PRIVACY_OFF) && !board_audio_privacy_event_allowed(BOARD_AUDIO_PRIVACY_MUTED)
          && board_audio_privacy_event_allowed(BOARD_AUDIO_PRIVACY_IDLE) && board_audio_privacy_event_allowed(BOARD_AUDIO_PRIVACY_LISTENING),
          "no event while off or muted");
}

/* `row-equals-line LINE`: exit 0 when the line parses to the Tab5's row (how the board file is held to it); `trace`: the golden scenario's log. */
int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "row-equals-line")) {
        board_audio_wiring_t wiring;
        char reason[BOARD_AUDIO_REASON_MAX] = "";
        const board_audio_wiring_t *row = board_audio_for_board("m5stack-tab5");
        if (board_audio_line_parse(argv[2], &wiring, reason, sizeof reason)) {
            printf("the board file's line is refused: %s\n", reason);
            return 1;
        }
        return row && !memcmp(&wiring, row, sizeof wiring) ? 0 : (puts("the board file and the row differ"), 1);
    }
    if (argc == 2 && !strcmp(argv[1], "trace")) {
        core_trace();
        return failures != 0;
    }
    id_cases();
    row_cases();
    line_cases();
    tone_cases();
    chime_cases();
    mix_cases();
    downsampler_cases();
    privacy_cases();
    core_cases();
    printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures != 0;
}
