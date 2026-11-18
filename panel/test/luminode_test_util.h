/* What the luminode test drivers share: a 64-bit FNV fold over bytes, and a file read whole (its length too: a document may hold NUL bytes). */
#ifndef LUMINODE_TEST_UTIL_H
#define LUMINODE_TEST_UTIL_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static inline uint64_t fnv_fold(uint64_t h, const void *p, size_t n)
{
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *) p)[i]) * 1099511628211ULL;
    return h;
}

static inline char *slurp(const char *path, size_t *length)
{
    FILE *f = fopen(path, "rb");
    char *text = NULL;
    size_t used = 0, room = 0;
    for (size_t got = f != NULL; got; used += got) {
        if (room - used < 4097u) text = realloc(text, room += 8192u);
        got = text ? fread(text + used, 1, room - used - 1u, f) : 0;
    }
    if (f) fclose(f);
    if (text) text[used] = 0;
    *length = used;
    return f ? text : NULL;
}
#endif
