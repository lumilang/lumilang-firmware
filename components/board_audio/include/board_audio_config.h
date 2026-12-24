/* @req AUD-1 @req AUD-10. A board's audio wiring, one row per board id or one line of `a...=` keys; plain C. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define BOARD_AUDIO_PART_MAX 16     /* "pi4ioe5v6408" and its terminator, with room */
#define BOARD_AUDIO_SLOT_MAX 8      /* TDM slots in one capture frame */
#define BOARD_AUDIO_REASON_MAX 48
#define BOARD_AUDIO_PLAIN_I2S "i2s"   /* the codec of a board whose speaker amplifier takes I2S itself (NS4168, MAX98357): no part on a bus */

typedef struct {
    char codec[BOARD_AUDIO_PART_MAX];    /* playback part: "es8388", "es8311", BOARD_AUDIO_PLAIN_I2S, "" none */
    int  codec_address;                  /* 7-bit, 0 for BOARD_AUDIO_PLAIN_I2S */
    char microphone[BOARD_AUDIO_PART_MAX];      /* capture part: "es7210", "es8311" (the codec's own ADC at its address), "pdm" (the chip's PDM decoder), "" none */
    int  microphone_address;
    int  microphone_slots;                      /* slots in a capture frame, 1-BOARD_AUDIO_SLOT_MAX */
    int  slot_left, slot_right;          /* the two microphones; right -1 for one */
    int  slot_reference, slot_headset;   /* the speaker's analogue loopback for echo cancelling, the 3.5 mm microphone; -1 none */
    int  i2c[2];                         /* sda, scl; -1 when no part sits on a bus */
    int  i2s[5];                         /* mclk, bclk, lrclk, data out, data in; mclk -1 when the codec takes its clock from bclk; a PDM microphone uses bclk and din */
    char amplifier_expander[BOARD_AUDIO_PART_MAX];   /* the chip the amplifier enable sits on ("pi4ioe5v6408", "tca9554", "xl9535"), "" a GPIO or none */
    int  amplifier_expander_address;           /* its address, 0 when it is a GPIO or none */
    int  amplifier_pin, amplifier_level;             /* its pin (expander pin or GPIO), -1 none, and the level that enables */
    int  dac_pin;                        /* the chip's own DAC output into an analogue amplifier, played instead of a codec; 0 none (no chip has one on GPIO0) */
    int  rate_hz;
    int  allowed_at_start;               /* the setup line turned microphones on; 0 until the user does (a stored choice wins) */
    int  microphone_power_pin, microphone_power_level;   /* the GPIO of a PDM microphone's power switch, -1 none, and the level that powers it */
} board_audio_wiring_t;

/* The board's row, or NULL: letter case and "_" against "-" do not count, a longer id is another board. */
const board_audio_wiring_t *board_audio_for_board(const char *board_id);
/* The id of row `row`, NULL past the last: how a test walks every row. */
const char *board_audio_board_id(size_t row);

/* The microphone is a PDM part read by the chip's PDM decoder, with no register bus. */
bool board_audio_microphone_is_pdm(const board_audio_wiring_t *wiring);

/* Keys: acodec=PART@0xAA|i2s amic=PART@0xAA/SLOTS amicmap=L,R,REF,HEADSET abus=SDA,SCL ai2s=MCLK,BCLK,LRCLK,DOUT,DIN (-1 a line not wired)
 * aamp=0xAA:PIN:LEVEL [aampc=CHIP, default pi4ioe5v6408]|aampg=GPIO:LEVEL adac=GPIO (alone)
 * apdm=CLK,DIN (alone: no codec, bus or I2S keys) amicpow=GPIO:LEVEL
 * arate=HZ aon=0|1; 0 or -1 with `reason`, refused whole. */
int board_audio_line_parse(const char *body, board_audio_wiring_t *wiring, char *reason, size_t reason_size);
