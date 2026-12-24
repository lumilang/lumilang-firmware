#pragma once
/* The HLK-LD2410 radar's serial protocol (Hi-Link "Serial Communication Protocol" V1.02; LD2410B V1.04 and LD2410C V1.00
 * read the same): its report and acknowledgement frames, and the configuration exchange that reads or writes the
 * farthest gates and the no-one duration. Pure logic, no port and no clock of its own. @req PLG-185 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LD2410_BAUD 256000u          /* the factory rate; 8 data bits, no parity, 1 stop bit */
#define LD2410_GATE_MIN 2u           /* a gate is 0.75 m; command 0x0060 takes 2..8 */
#define LD2410_GATE_MAX 8u
#define LD2410_FRAME_MAX 64u         /* the longest frame the protocol sends: engineering data, 45 bytes */
#define LD2410_COMMAND_MAX 32u       /* the longest command: 0x0060, 30 bytes */
#define LD2410_REPLY_MS 1000u        /* an acknowledgement later than this counts as none */

typedef struct {
    uint8_t state;               /* 0 nobody, 1 moving, 2 still, 3 both */
    uint16_t moving_centimetres, still_centimetres, detection_centimetres;
    uint8_t moving_energy, still_energy;   /* 0..100 */
} ld2410_target_t;

typedef struct {
    uint8_t moving_gate, still_gate;   /* the farthest gate each kind of target is detected at */
    uint16_t hold_seconds;                   /* the no-one duration: how long presence stays after the last target */
} ld2410_settings_t;

typedef struct {
    uint16_t word;              /* the command word acknowledged, without the 0x0100 bit */
    bool ok;                    /* status 0 */
    bool has_settings;          /* a read-parameters answer, decoded into settings */
    ld2410_settings_t settings;
} ld2410_answer_t;

typedef enum { LD2410_NONE, LD2410_TARGET, LD2410_ANSWER } ld2410_kind_t;

/* Reassembles frames from bytes in any cut; garbage, a bad length or a bad tail drops the frame and resynchronises. */
typedef struct {
    uint8_t frame[LD2410_FRAME_MAX];
    size_t length;
} ld2410_parser_t;

/* One byte in: LD2410_TARGET with `target` filled, LD2410_ANSWER with `answer` filled, or LD2410_NONE. */
ld2410_kind_t ld2410_feed(ld2410_parser_t *parser, uint8_t byte, ld2410_target_t *target, ld2410_answer_t *answer);

/* Gates in 2..8 and any hold. */
bool ld2410_settings_valid(const ld2410_settings_t *settings);

typedef enum {
    LD2410_SETUP_IDLE,        /* nothing asked yet */
    LD2410_SETUP_BUSY,
    LD2410_SETUP_READ,        /* read only: `have` holds what the radar stores */
    LD2410_SETUP_UNCHANGED,   /* the radar already stored what was asked: nothing written */
    LD2410_SETUP_WRITTEN,
    LD2410_SETUP_FAILED,      /* refused or unanswered; configuration mode was closed */
} ld2410_result_t;

/* The configuration exchange: open, read the parameters, write them only where they differ from what was asked, close. */
typedef struct {
    uint8_t step;
    bool writing;
    bool have_known;
    ld2410_settings_t want, have;
    int64_t sent_ms;
    ld2410_result_t result;      /* BUSY while it runs, then how it ended */
    ld2410_result_t closing_as;  /* the result once the radar acknowledges the close */
} ld2410_setup_t;

/* Starts an exchange that writes `want`, or only reads with NULL; the first command's bytes into `out`, 0 while one runs. */
size_t ld2410_setup_begin(ld2410_setup_t *setup, const ld2410_settings_t *want, int64_t now_ms, uint8_t *out, size_t room);

/* An acknowledgement arrived (`answer`), or only time passed (NULL): the next command's bytes into `out`, or 0. */
size_t ld2410_setup_next(ld2410_setup_t *setup, const ld2410_answer_t *answer, int64_t now_ms, uint8_t *out, size_t room);

bool ld2410_setup_busy(const ld2410_setup_t *setup);
