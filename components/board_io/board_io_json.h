/* @req HW-157. A bounded JSON writer for board_io's two reports; names are ASCII identifiers, so nothing is escaped. */
#pragma once

#include <stdarg.h>
#include <stdio.h>

typedef struct {
    char  *out;
    size_t size, used;   /* used counts what was asked for, so a short buffer shows as used >= size */
} board_io_json_t;

static inline void board_io_json_put(board_io_json_t *json, const char *format, ...) __attribute__((format(printf, 2, 3)));
static inline void board_io_json_put(board_io_json_t *json, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int wrote = vsnprintf(json->used < json->size ? json->out + json->used : NULL,
                          json->used < json->size ? json->size - json->used : 0, format, arguments);
    va_end(arguments);
    json->used += wrote > 0 ? (size_t) wrote : 0;
}

/* The length written, or -1 when `size` was too small. */
static inline int board_io_json_done(const board_io_json_t *json)
{
    return json->used < json->size ? (int) json->used : -1;
}
