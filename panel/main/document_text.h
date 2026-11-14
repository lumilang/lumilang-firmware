/* A state's text for a document of the panel's own screens, written a piece at a time. `used` counts every byte asked
 * for, so a short buffer shows as used >= size. Static inline: the host tests build each screen alone. */
#pragma once

#include <stdarg.h>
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

/* The hundredths of a percent of `room` whose `at` puts a `box` wide child's first pixel at `first`: lumilang's at_offset()
 * rounds them back to exactly that pixel. */
static inline int document_hundredths(int first, int box, int room)
{
    int twice = (first - room / 2 + box / 2) * 20000;
    return 5000 + (twice + (twice < 0 ? -room : room)) / (2 * room);
}
