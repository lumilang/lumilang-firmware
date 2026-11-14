/* A document's text, written a piece at a time by the panel's own screens. `used` counts every byte asked
 * for, so a short buffer shows as used >= size and a pass with no `text` sizes the one that writes. Static inline: the
 * host tests build each screen alone. */
#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef struct {
    char *text;
    size_t size, used;
} document_text_t;

static inline void document_put(document_text_t *document, const char *format, ...) __attribute__((format(printf, 2, 3)));
static inline void document_put(document_text_t *document, const char *format, ...)
{
    size_t room = document->used < document->size ? document->size - document->used : 0;   /* no text: size 0 */
    va_list arguments;
    va_start(arguments, format);
    int wrote = vsnprintf(room ? document->text + document->used : NULL, room, format, arguments);
    va_end(arguments);
    document->used += wrote > 0 ? (size_t) wrote : 0;
}

/* `bytes` as base64, written straight into the document: an inline image's `data`. */
static inline void document_put_base64(document_text_t *document, const unsigned char *bytes, size_t count)
{
    static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t first = 0; first < count; first += 3) {
        unsigned group = 0;
        for (size_t offset = 0; offset < 3; offset++) {
            group = group << 8 | (first + offset < count ? bytes[first + offset] : 0);
        }
        for (size_t character = 0; character < 4; character++) {
            bool padding = first + character > count;   /* 3 bytes make 4 characters; a missing byte is an '=' */
            document_put(document, "%c", padding ? '=' : ALPHABET[group >> (18 - 6 * character) & 63]);
        }
    }
}

/* The hundredths of a percent of `room` whose `at` puts a `box` wide child's first pixel at `first`: lumilang's at_offset()
 * rounds them back to exactly that pixel. */
static inline int document_hundredths(int first, int box, int room)
{
    int twice = (first - room / 2 + box / 2) * 20000;
    return 5000 + (twice + (twice < 0 ? -room : room)) / (2 * room);
}

/* `"width":w,"height":h,"at":[x,y]` for a `width` x `height` node whose top-left corner is (left, top) of a
 * `room_width` x `room_height` box. */
static inline void document_place(document_text_t *document, int left, int top, int width, int height, int room_width,
                                  int room_height)
{
    int x = document_hundredths(left, width, room_width), y = document_hundredths(top, height, room_height);
    document_put(document, "\"width\":%d,\"height\":%d,\"at\":[%d.%02d,%d.%02d]", width, height, x / 100, x % 100, y / 100,
                 y % 100);
}
