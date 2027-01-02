/* A file whole, for the tests that take files by name. @req SEC-2 */
#pragma once
#include <stdio.h>
#include <stdlib.h>

static unsigned char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    unsigned char *bytes = malloc(size > 0 ? (size_t) size : 1);   /* exactly the file: ASan sees a read past it */
    *length = bytes != NULL && fread(bytes, 1, (size_t) size, file) == (size_t) size ? (size_t) size : 0;
    fclose(file);
    return bytes;
}
