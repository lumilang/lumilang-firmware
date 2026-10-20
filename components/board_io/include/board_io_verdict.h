/* @req HW-157. Why a setup line is refused and which key is at fault. Portable C: no ESP-IDF, so plain cc tests it. */
#pragma once

/* One code per kind of refusal; the word is the spelling lumilang-tools' vectors/setup_line.json and the service use. */
typedef enum {
    BOARD_IO_REJECT_NONE = 0,
    BOARD_IO_REJECT_SYNTAX,         /* "value": a value outside its kind, or a line too long or not ASCII */
    BOARD_IO_REJECT_UNKNOWN_KEY,    /* "unknown": a key the grammar does not have */
    BOARD_IO_REJECT_FORBIDDEN_KEY,  /* "forbidden": a credential or a secret-like key, never read */
    BOARD_IO_REJECT_REPEATED_KEY,   /* "repeated" */
    BOARD_IO_REJECT_MISSING,        /* "required": a key the line cannot do without */
    BOARD_IO_REJECT_PIN_RESERVED,   /* "pin_reserved": flash, PSRAM, console or native USB on this chip */
    BOARD_IO_REJECT_PIN_ABSENT,     /* "pin_absent": a GPIO this chip lacks */
    BOARD_IO_REJECT_BUS_ON_CHIP,    /* "bus_on_chip": this chip or this image opens no such display bus */
    BOARD_IO_REJECT_NO_DRIVER,      /* "no_driver": no driver of its own for this controller on this bus */
    BOARD_IO_REJECT_COUNT
} board_io_reject_t;

#define BOARD_IO_KEY_BYTES 17   /* a key cut at 16 characters, as the service words it, and its terminator */

typedef struct {
    board_io_reject_t code;
    char              key[BOARD_IO_KEY_BYTES];   /* the key at fault, "" for the line as a whole */
} board_io_verdict_t;

/* The code's wire word ("value", "pin_absent"), "ok" for NONE. */
const char *board_io_reject_word(board_io_reject_t code);
/* The code as a sentence a person can read. */
const char *board_io_reject_text(board_io_reject_t code);
