/* @req HW-157. A setup line read once for both firmwares: the grammar of lumilang-tools' setup_fields.json, each refusal
 * with its reason and the key at fault. Portable C: plain cc tests it against the service's vectors. */
#pragma once

#include <stddef.h>

#include "board_io_verdict.h"

#define BOARD_IO_LINE_TEXT_BYTES 512   /* a line body at most (the schema's body limit) and its terminator */
#define BOARD_IO_LINE_FIELDS_MAX 68    /* the schema's keys; board_io_line.c fails the build when it outgrows this */
#define BOARD_IO_LINE_PROBLEMS 8       /* the refusals kept, in the order met; the first decides */

typedef struct {
    char               text[BOARD_IO_LINE_TEXT_BYTES];   /* the words, each cut at its '=' and its end */
    const char        *value[BOARD_IO_LINE_FIELDS_MAX];  /* by schema row; NULL where the line has no such key */
    board_io_verdict_t problem[BOARD_IO_LINE_PROBLEMS];
    int                problem_count;
} board_io_line_t;

typedef enum { BOARD_IO_PIN_FREE, BOARD_IO_PIN_RESERVED, BOARD_IO_PIN_ABSENT } board_io_pin_class_t;
/* What the caller's chip says of a GPIO; the probe answers from its tables and measurements, the panel from the board. */
typedef board_io_pin_class_t (*board_io_pin_classify_t)(void *context, int gpio);

/* Reads `text` (a line body, no verb) into `line`, whole or with its refusals listed; returns the first refusal, code
 * NONE for an accepted line. `classify` NULL skips the chip's pin check. */
board_io_verdict_t board_io_line_parse(const char *text, board_io_pin_classify_t classify, void *context,
                                       board_io_line_t *line);

/* The value of `key`, or NULL when the line has none. */
const char *board_io_line_value(const board_io_line_t *line, const char *key);

/* The accepted line in the schema's order, one space apart: the form its content address is taken of. The length
 * written, or -1 for a refused line or a buffer too small. */
int board_io_line_write(const board_io_line_t *line, char *out, size_t size);
