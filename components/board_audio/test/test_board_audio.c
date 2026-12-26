/* @req AUD-1 @req AUD-9 @req AUD-7 @req AUD-10. The portable half: board row, id lookup, line grammar, tone, chime, TDM pick, 48 to 16 kHz. Host tier only. */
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
    CHECK(board_audio_for_board("seeed-reterminal-sticky") && board_audio_for_board("seeed_reterminal_e1001"), "the PDM boards have rows");
}

/* A PDM row: the microphone alone on `clock` and `data`, its switch on `power` (high on) or none, no bus, no other pin. */
static void pdm_row_check(const char *board, int clock, int data, int power)
{
    const board_audio_wiring_t *row = board_audio_for_board(board);
    if (!row) {
        printf("FAIL %s has no row\n", board);
        failures++;
        return;
    }
    CHECK(board_audio_microphone_is_pdm(row) && !row->codec[0] && row->rate_hz == 16000, "a PDM microphone alone, 16 kHz");
    CHECK(row->i2s[1] == clock && row->i2s[4] == data, "its clock and data pins");
    CHECK(row->i2s[0] == -1 && row->i2s[2] == -1 && row->i2s[3] == -1 && row->i2c[0] == -1 && row->i2c[1] == -1, "no other I2S pin, no bus");
    CHECK(row->microphone_slots == 1 && row->slot_left == 0 && row->slot_right == -1 && row->amplifier_pin == -1, "one slot, no amplifier");
    CHECK(row->microphone_power_pin == power && row->microphone_power_level == (power >= 0), "the microphone's power switch");
}

static void pdm_row_cases(void)
{
    const board_audio_wiring_t *tab5 = board_audio_for_board("m5stack-tab5");
    CHECK(tab5 && tab5->microphone_power_pin == -1 && !board_audio_microphone_is_pdm(tab5), "the Tab5's microphones have no switch of their own");
    pdm_row_check("seeed_reterminal_sticky", 19, 20, 38);
    pdm_row_check("seeed_reterminal_e1001", 42, 41, 38);
    const board_audio_wiring_t *crowpanel = board_audio_for_board("elecrow_crowpanel_101_p4");
    CHECK(crowpanel && !board_audio_microphone_is_pdm(crowpanel), "the CrowPanel's row is V2.0's codec, not V1.x's PDM microphone");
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
    CHECK(!strcmp(row->amplifier_expander, "pi4ioe5v6408"), "the Tab5's amplifier sits on a PI4IOE5V6408");
}

static void es8311_row_cases(void)
{
    const board_audio_wiring_t *single_codec = board_audio_for_board("jc8012p4a1");
    if (!single_codec) {
        CHECK(0, "the JC8012P4A1 has a row");
        return;
    }
    CHECK(!strcmp(single_codec->codec, "es8311") && single_codec->codec_address == 0x18 && !strcmp(single_codec->microphone, "es8311")
          && single_codec->microphone_address == 0x18 && single_codec->microphone_slots == 2 && single_codec->slot_left == 0 && single_codec->slot_right == -1,
          "the JC8012P4A1: one ES8311 for speaker and microphone");
    CHECK(single_codec->i2s[0] == 13 && single_codec->i2s[4] == 11 && !single_codec->amplifier_expander[0] && single_codec->amplifier_pin == 20
          && single_codec->amplifier_level == 1, "its MCLK and data-in lines, amplifier GPIO20 high");
}

static void speaker_only_row_cases(void)
{
    const board_audio_wiring_t *reterminal = board_audio_for_board("seeed_reterminal_d1001");
    CHECK(reterminal && !reterminal->microphone[0] && reterminal->i2s[4] == -1 && !strcmp(reterminal->amplifier_expander, "xl9535")
          && reterminal->amplifier_pin == 11, "the reTerminal D1001: speaker only, amplifier on the PCA9535's line 11");
}

/* A row as the `a...=` line that says the same. */
static void row_line(const board_audio_wiring_t *row, char *line, size_t size)
{
    size_t used = 0;
    if (board_audio_microphone_is_pdm(row)) {
        used = (size_t) snprintf(line, size, "apdm=%d,%d arate=%d", row->i2s[1], row->i2s[4], row->rate_hz);
        if (row->microphone_power_pin >= 0) {
            snprintf(line + used, size - used, " amicpow=%d:%d", row->microphone_power_pin, row->microphone_power_level);
        }
        return;
    }
    if (!strcmp(row->codec, BOARD_AUDIO_PLAIN_I2S)) {
        used += (size_t) snprintf(line + used, size - used, "acodec=i2s ");
    } else if (row->codec[0]) {
        used += (size_t) snprintf(line + used, size - used, "acodec=%s@0x%02x ", row->codec, row->codec_address);
    }
    if (row->microphone[0]) {
        used += (size_t) snprintf(line + used, size - used, "amic=%s@0x%02x/%d amicmap=%d,%d,%d,%d ", row->microphone, row->microphone_address, row->microphone_slots,
                                  row->slot_left, row->slot_right, row->slot_reference, row->slot_headset);
    }
    if (row->dac_pin > 0) {
        used += (size_t) snprintf(line + used, size - used, "adac=%d arate=%d", row->dac_pin, row->rate_hz);
    } else {
        used += row->i2c[0] < 0 ? 0 : (size_t) snprintf(line + used, size - used, "abus=%d,%d ", row->i2c[0], row->i2c[1]);
        used += (size_t) snprintf(line + used, size - used, "ai2s=%d,%d,%d,%d,%d arate=%d", row->i2s[0], row->i2s[1], row->i2s[2], row->i2s[3], row->i2s[4],
                                  row->rate_hz);
    }
    if (row->amplifier_expander[0]) {
        snprintf(line + used, size - used, " aampc=%s aamp=0x%02x:%d:%d", row->amplifier_expander, row->amplifier_expander_address, row->amplifier_pin,
                 row->amplifier_level);
    } else if (row->amplifier_pin >= 0) {
        snprintf(line + used, size - used, " aampg=%d:%d", row->amplifier_pin, row->amplifier_level);
    }
}

/* Every row is one the line grammar accepts and gives back whole: no pin twice, a part to drive, the lines its parts need. */
static void every_row_cases(void)
{
    size_t rows = 0;
    for (const char *board; (board = board_audio_board_id(rows)); rows++) {
        const board_audio_wiring_t *row = board_audio_for_board(board);
        board_audio_wiring_t parsed;
        char line[256], reason[BOARD_AUDIO_REASON_MAX] = "", what[160];
        row_line(row, line, sizeof line);
        bool whole = board_audio_line_parse(line, &parsed, reason, sizeof reason) == 0 && !memcmp(&parsed, row, sizeof parsed);
        snprintf(what, sizeof what, "%s: its line parses to its row (%s)", board, reason);
        CHECK(whole, what);
        for (size_t other = 0; other < rows; other++) {
            snprintf(what, sizeof what, "%s: one row per id", board);
            CHECK(board_audio_for_board(board_audio_board_id(other)) != row, what);
        }
    }
    CHECK(rows >= 16, "the Tab5 and the ES8311 boards have rows");
}

/* Every line in `lines` is refused, with a reason. */
static void refused_check(const char *const *lines, size_t count)
{
    board_audio_wiring_t wiring;
    char reason[BOARD_AUDIO_REASON_MAX];
    for (size_t row_index = 0; row_index < count; row_index++) {
        char what[160];
        snprintf(what, sizeof what, "refused: \"%s\"", lines[row_index]);
        reason[0] = '\0';
        CHECK(board_audio_line_parse(lines[row_index], &wiring, reason, sizeof reason) == -1 && reason[0], what);
    }
}

static void dac_row_cases(void)
{
    const board_audio_wiring_t *four_inch = board_audio_for_board("hosyond_esp32_32e_e32r40t"), *two_point_eight = board_audio_for_board("esp32_2432s028r");
    CHECK(four_inch && four_inch->dac_pin == 26 && !four_inch->codec[0] && !four_inch->microphone[0] && four_inch->i2c[0] == -1 && four_inch->i2s[3] == -1,
          "the E32R40T plays through the DAC on IO26, no part on a bus");
    CHECK(four_inch && four_inch->amplifier_expander_address == 0 && four_inch->amplifier_pin == 4 && four_inch->amplifier_level == 0, "its SC8002B is enabled by IO4 low");
    CHECK(two_point_eight && two_point_eight->dac_pin == 26 && two_point_eight->amplifier_pin == -1, "the 2432S028R's amplifier has no switch");
    CHECK(board_audio_for_board("m5stack-tab5")->dac_pin == 0 && board_audio_for_board("jc8012p4a1")->dac_pin == 0, "a codec row has no DAC speaker");
}

/* The codec-less rows: plain I2S out on three lines, no bus, no microphone, no switch; test_board_audio.py holds the pins to the corpus. */
static void plain_row_cases(void)
{
    static const char *const BOARDS[] = {"jc3248w535", "jc8048w550c", "esp32_8048s070c", "WT32_SC01_PLUS"};
    for (size_t board_index = 0; board_index < sizeof BOARDS / sizeof BOARDS[0]; board_index++) {
        const board_audio_wiring_t *row = board_audio_for_board(BOARDS[board_index]);
        CHECK(row && !strcmp(row->codec, BOARD_AUDIO_PLAIN_I2S) && !row->microphone[0] && row->i2c[0] == -1 && row->i2c[1] == -1, "a plain I2S row, no bus");
        CHECK(row && row->i2s[0] == -1 && row->i2s[4] == -1 && row->i2s[1] >= 0 && row->i2s[2] >= 0 && row->i2s[3] >= 0, "BCLK, LRCLK and DOUT only");
        CHECK(row && row->amplifier_pin == -1 && row->dac_pin == 0 && row->rate_hz == 16000, "no switch, no DAC, 16 kHz");
    }
}

/* `acodec=i2s` and the -1 of an unused line: accepted forms, then each refused whole with a reason. */
static void plain_line_cases(void)
{
    board_audio_wiring_t wiring;
    char reason[BOARD_AUDIO_REASON_MAX];
    CHECK(board_audio_line_parse("acodec=i2s ai2s=-1,42,2,41,-1", &wiring, reason, sizeof reason) == 0 && !memcmp(&wiring, board_audio_for_board("jc3248w535"), sizeof wiring),
          "a plain I2S line needs no bus and equals its row");
    CHECK(board_audio_line_parse("acodec=i2s ai2s=-1,22,21,23,-1 aampg=30:0", &wiring, reason, sizeof reason) == 0 && wiring.amplifier_pin == 30 && wiring.amplifier_level == 0
          && wiring.i2c[0] == -1, "a plain I2S amplifier with an enable line, low to play");
    CHECK(board_audio_line_parse("amic=es7210@0x40/1 amicmap=0,-1,-1,-1 abus=31,32 ai2s=30,27,29,-1,28", &wiring, reason, sizeof reason) == 0 && wiring.slot_right == -1
          && wiring.i2s[3] == -1, "one microphone, no speaker line: -1 is a value");
    static const char *const REFUSED[] = {
        "acodec=i2s ai2s=-1,42,2,-1,-1", "acodec=i2s ai2s=-1,-1,2,41,-1", "acodec=i2s ai2s=-1,42,-1,41,-1",           /* no DOUT, no BCLK, no LRCLK */
        "acodec=i2s ai2s=-1,42,2,41,-1 aampg=41:1", "acodec=i2s ai2s=-1,42,2,41,-1 aamp=0x43:1:1",                   /* switch on DOUT; expander, no bus */
        "acodec=i2s", "acodec=i2s@0x10 ai2s=-1,42,2,41,-1", "acodec=es8388@0x10 ai2s=-1,42,2,41,-1",                 /* no lines; i2s has no address; a codec, no bus */
        "acodec=i2s ai2s=-1,42,2,41,-2", "acodec=i2s ai2s=-1,42,2,41,-", "acodec=i2s adac=26 ai2s=-1,42,2,41,-1",    /* -2, a bare sign, a DAC too */
        "amic=es7210@0x40/1 amicmap=0,-1,-1,-1 abus=31,32 ai2s=30,27,29,26,-1",                                      /* a microphone, no DIN */
    };
    refused_check(REFUSED, sizeof REFUSED / sizeof REFUSED[0]);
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
    CHECK(board_audio_line_parse("adac=26 aampg=4:0", &wiring, reason, sizeof reason) == 0
          && !memcmp(&wiring, board_audio_for_board("hosyond_esp32_32e_e32r40t"), sizeof wiring), "a DAC line equals the E32R40T's row");
    CHECK(board_audio_line_parse("adac=26", &wiring, reason, sizeof reason) == 0 && !memcmp(&wiring, board_audio_for_board("esp32_2432s028r"), sizeof wiring),
          "a DAC alone equals the 2432S028R's row");
}

/* The ES8311 rows' forms: an amplifier on a TCA9554, lines not wired, -1 slots. */
static void es8311_line_cases(void)
{
    board_audio_wiring_t wiring;
    char reason[BOARD_AUDIO_REASON_MAX];
    CHECK(board_audio_line_parse("acodec=es8311@0x18 abus=8,7 ai2s=12,13,15,16,-1 aamp=0x20:7:1 aampc=TCA9554", &wiring, reason, sizeof reason) == 0
          && !strcmp(wiring.amplifier_expander, "tca9554") && wiring.amplifier_expander_address == 0x20 && wiring.i2s[4] == -1,
          "a TCA9554 amplifier after aamp, no microphone line");
    CHECK(board_audio_line_parse("amic=es7210@0x40/4 amicmap=0,2,-1,-1 abus=31,32 ai2s=30,27,29,26,28", &wiring, reason, sizeof reason) == 0
          && wiring.slot_reference == -1 && wiring.slot_headset == -1, "-1 is a slot not wired");
    CHECK(board_audio_line_parse("acodec=es8311@0x18 abus=8,7 ai2s=-1,13,15,16,-1 aampg=5:1", &wiring, reason, sizeof reason) == 0,
          "two lines not wired are not one GPIO named twice");
    CHECK(board_audio_line_parse("aampc=tca9554 acodec=es8311@0x18 abus=8,7 ai2s=-1,13,15,16,14 aamp=0x20:7:1", &wiring, reason, sizeof reason) == 0
          && !strcmp(wiring.amplifier_expander, "tca9554") && wiring.i2s[0] == -1, "aampc before aamp, the codec clocked from BCLK");
}

static void refused_cases(void)
{
    board_audio_wiring_t wiring;
    char reason[BOARD_AUDIO_REASON_MAX];
    static const char *const REFUSED[] = {
        "adac=26 acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,25,28", "adac=26 amic=es7210@0x40/1 amicmap=0,-1,-1,-1 abus=31,32 ai2s=30,27,29,25,28",
        "adac=26 apdm=19,20", "adac=26 abus=31,32", "adac=26 ai2s=30,27,29,25,28",                                                       /* a DAC with a bus */
        "adac=26 aampg=26:0", "adac=55", "adac=-1", "adac=0", "adac=26x", "adac=26 adac=25",                                 /* a pin twice, range, twice */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aampg=27:1",                                           /* the amplifier on an I2S pin */
        "", "acodec=es8388@0x10", "abus=31,32 ai2s=30,27,29,26,28",                                               /* nothing to drive, no bus, no codec */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 acodec=es8388@0x10",                                   /* a key twice */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 anything=1",                                           /* an unknown key */
        "acodec=es8388@0x07 abus=31,32 ai2s=30,27,29,26,28", "acodec=es8388@0x78 abus=31,32 ai2s=30,27,29,26,28", /* address range */
        "acodec=es8388 abus=31,32 ai2s=30,27,29,26,28", "acodec=@0x10 abus=31,32 ai2s=30,27,29,26,28",
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,55", "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26",     /* GPIO 55, four pins */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,31,26,28",                                                      /* GPIO 31 twice */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aamp=0x43:1:1 aampg=5:1",                              /* two amplifier switches */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aamp=0x43:16:1",                                       /* expander pin 16 */
        "adac=26 aamp=0x24:1:1,0x25:2:1", "adac=26 aamp=0x24:1:1,0x25:2:1,0x26:3:1,0x27:4:1",                     /* two and four expander pins */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 arate=7999", "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 arate=16000x",
        "amic=es7210@0x40/4 amicmap=0,1,1,3 abus=31,32 ai2s=30,27,29,26,28",                                       /* a slot twice */
        "amic=es7210@0x40/2 amicmap=0,2,-1,-1 abus=31,32 ai2s=30,27,29,26,28",                                     /* a slot beyond the frame */
        "amic=es7210@0x40/4 amicmap=-1,1,-1,-1 abus=31,32 ai2s=30,27,29,26,28",                                    /* no left microphone */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 =1",
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aon=2", "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aon=",
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 aleft=1",                                              /* a key that was removed */
        "acodec=es8311@0x18 abus=8,7 ai2s=12,13,15,16,14 aampc=tca9554",                                          /* a chip without aamp */
        "acodec=es8311@0x18 abus=8,7 ai2s=12,13,15,16,14 aamp=0x20:7:1 aampc=tca-9554",                           /* a chip name with a dash */
        "acodec=es8311@0x18 abus=8,7 ai2s=12,13,15,-1,14", "amic=es8311@0x18/2 amicmap=0,-1,-1,-1 abus=8,7 ai2s=12,13,15,16,-1", /* the part's data line */
        "acodec=es8311@0x18 abus=8,7 ai2s=12,-1,15,16,14", "acodec=es8311@0x18 abus=8,7 ai2s=12,13,-1,16,14",     /* no bit or word clock */
        "acodec=es8311@0x18 abus=8,7 ai2s=12,13,15,16,-2", "acodec=es8311@0x18 abus=8,7 ai2s=12,13,15,16,-10",    /* only -1 is no line */
        "acodec=es8311@0x18 abus=-1,7 ai2s=12,13,15,16,14",                                                       /* an I2C line is always wired */
    };
    refused_check(REFUSED, sizeof REFUSED / sizeof REFUSED[0]);
    char over[400];
    memset(over, 'a', sizeof over - 1);
    over[sizeof over - 1] = '\0';
    CHECK(board_audio_line_parse(over, &wiring, reason, sizeof reason) == -1, "a line over 255 characters is refused");
}

static void pdm_line_cases(void)
{
    board_audio_wiring_t wiring;
    char reason[BOARD_AUDIO_REASON_MAX];
    const board_audio_wiring_t *row;
    static const struct {
        const char *line, *board;
    } PDM_LINES[] = {{"apdm=19,20 amicpow=38:1", "seeed_reterminal_sticky"}, {"amicpow=38:1 apdm=42,41", "seeed_reterminal_e1001"}};
    for (size_t line_index = 0; line_index < sizeof PDM_LINES / sizeof PDM_LINES[0]; line_index++) {
        char what[96];
        snprintf(what, sizeof what, "\"%s\" is the row of %s", PDM_LINES[line_index].line, PDM_LINES[line_index].board);
        row = board_audio_for_board(PDM_LINES[line_index].board);
        CHECK(board_audio_line_parse(PDM_LINES[line_index].line, &wiring, reason, sizeof reason) == 0 && row && !memcmp(&wiring, row, sizeof wiring), what);
    }
    CHECK(board_audio_line_parse("apdm=19,20 amicpow=5:0", &wiring, reason, sizeof reason) == 0 && wiring.microphone_power_pin == 5
          && wiring.microphone_power_level == 0, "a switch low on");
    static const char *const REFUSED[] = {
        "apdm=19,20 acodec=es8388@0x10", "apdm=19,20 abus=31,32", "apdm=19,20 ai2s=30,27,29,26,28", "apdm=19,20 amic=es7210@0x40/4",   /* PDM with another part */
        "apdm=19,20 amicpow=20:1", "apdm=19,19", "apdm=19,55", "apdm=19", "apdm=19,20 amicpow=38:2", "apdm=19,20 amicpow=38",            /* pins, levels */
        "acodec=es8388@0x10 abus=31,32 ai2s=30,27,29,26,28 amicpow=38:1",                                          /* a switch with no microphone */
        "amic=es7210@0x40/4 amicmap=0,2,1,3 abus=31,32 ai2s=30,27,29,26,28 amicpow=5:0",                            /* a switch under a codec's ADC */
        "amic=pdm@0x40/4 amicmap=0,2,1,3 abus=31,32 ai2s=30,27,29,26,28", "apdm=19,20 amicpow=38:1 aampg=38:1",     /* pdm as a part name, a shared switch */
    };
    refused_check(REFUSED, sizeof REFUSED / sizeof REFUSED[0]);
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
    const int16_t pairs[] = {-32768, 0, -1, 0, 0, 0, 255, 0, 256, -32768, 32767, 0};
    uint8_t codes[6];
    board_audio_to_dac(pairs, 6, codes);
    CHECK(codes[0] == 0 && codes[1] == 127 && codes[2] == 128 && codes[3] == 128 && codes[4] == 129 && codes[5] == 255, "16-bit left channel to 8-bit DAC codes, 0 at 128");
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

/* `row-equals-line LINE [BOARD]`: exit 0 when the line parses to the row of BOARD, the Tab5 by default (how a board file is held to it); `rows`:
 * each row's id and line; `trace NAME`: the golden scenario's log. */
int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "rows")) {
        for (size_t row = 0; board_audio_board_id(row); row++) {
            char line[256];
            row_line(board_audio_for_board(board_audio_board_id(row)), line, sizeof line);
            printf("%s %s\n", board_audio_board_id(row), line);
        }
        return 0;
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "row-equals-line")) {
        board_audio_wiring_t wiring;
        char reason[BOARD_AUDIO_REASON_MAX] = "";
        const board_audio_wiring_t *row = board_audio_for_board(argc == 4 ? argv[3] : "m5stack-tab5");
        if (board_audio_line_parse(argv[2], &wiring, reason, sizeof reason)) {
            printf("the board file's line is refused: %s\n", reason);
            return 1;
        }
        return row && !memcmp(&wiring, row, sizeof wiring) ? 0 : (puts("the board file and the row differ"), 1);
    }
    if (argc == 3 && !strcmp(argv[1], "trace")) {
        return core_trace(argv[2]) ? failures != 0 : 2;
    }
    id_cases();
    row_cases();
    pdm_row_cases();
    es8311_row_cases();
    speaker_only_row_cases();
    dac_row_cases();
    plain_row_cases();
    every_row_cases();
    line_cases();
    pdm_line_cases();
    plain_line_cases();
    es8311_line_cases();
    refused_cases();
    tone_cases();
    chime_cases();
    mix_cases();
    downsampler_cases();
    privacy_cases();
    core_cases();
    printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures != 0;
}
