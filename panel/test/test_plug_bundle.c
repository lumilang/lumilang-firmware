/* plug_bundle_join() on every file named: "<file> ok <sha256 of the joined bytes> <length>" or "<file> refused <why>".
 * test_plug_bundle.py builds the files and holds each line to its Python reference. @req PLG-126 @req SEC-2 */
#include <stdio.h>
#include <stdlib.h>

#include "lumibundle.h"
#include "plug_bundle.h"

static void *allocate(size_t size) { return malloc(size); }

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

int main(int count, char **paths)
{
    const lumibundle_ops_t *operations = lumibundle_port_ops();
    if (operations == NULL || operations->inflate == NULL) {
        fprintf(stderr, "test_plug_bundle: this host has no libcrypto or zlib to lend the reader\n");
        return 2;
    }
    for (int path_index = 1; path_index < count; path_index++) {
        size_t length = 0, joined = 0;
        unsigned char *bytes = read_file(paths[path_index], &length);
        char why[96] = "";
        char *text = bytes != NULL ? plug_bundle_join(bytes, length, operations, allocate, &joined, why, sizeof why) : NULL;
        if (text != NULL) {
            uint8_t digest[LUMIBUNDLE_DIGEST];
            operations->sha256(text, joined, digest);
            printf("%s ok ", paths[path_index]);
            for (size_t at = 0; at < sizeof digest; at++) printf("%02x", digest[at]);
            printf(" %zu%s\n", joined, text[joined] != '\0' ? " unterminated" : "");
        } else {
            printf("%s refused %s\n", paths[path_index], why[0] ? why : "(no reason)");
        }
        free(text);
        free(bytes);
    }
    return 0;
}
