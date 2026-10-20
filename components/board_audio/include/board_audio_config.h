/* @req AUD-1. A board's audio wiring, one row per board id or one line of `a...=` keys; plain C. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define BOARD_AUDIO_PART_MAX 16     /* "es8388" and its terminator, with room */
#define BOARD_AUDIO_SLOT_MAX 8      /* TDM slots in one capture frame */
#define BOARD_AUDIO_REASON_MAX 48

typedef struct {
    char codec[BOARD_AUDIO_PART_MAX];    /* playback part, "" none */
    int  codec_address;                  /* 7-bit */
    char microphone[BOARD_AUDIO_PART_MAX];      /* capture part, "" none */
    int  microphone_address;
    int  microphone_slots;                      /* slots in a capture frame, 1-BOARD_AUDIO_SLOT_MAX */
    int  slot_left, slot_right;          /* the two microphones; right -1 for one */
    int  slot_reference, slot_headset;   /* the speaker's analogue loopback for echo cancelling, the 3.5 mm microphone; -1 none */
    int  i2c[2];                         /* sda, scl */
    int  i2s[5];                         /* mclk, bclk, lrclk, data out, data in */
    int  amplifier_expander_address;           /* the expander the amplifier enable sits on, 0 when it is a GPIO or none */
    int  amplifier_pin, amplifier_level;             /* its pin (expander pin or GPIO), -1 none, and the level that enables */
    int  rate_hz;
    int  allowed_at_start;               /* the setup line turned microphones on; 0 until the user does (a stored choice wins) */
} board_audio_wiring_t;

/* The board's row, or NULL: letter case and "_" against "-" do not count, a longer id is another board. */
const board_audio_wiring_t *board_audio_for_board(const char *board_id);

/* Keys: acodec=PART@0xAA amic=PART@0xAA/SLOTS amicmap=L,R,REF,HEADSET abus=SDA,SCL ai2s=MCLK,BCLK,LRCLK,DOUT,DIN aamp=0xAA:PIN:LEVEL|aampg=GPIO:LEVEL arate=HZ aon=0|1; 0 or -1 with `reason`, refused whole. */
int board_audio_line_parse(const char *body, board_audio_wiring_t *wiring, char *reason, size_t reason_size);
