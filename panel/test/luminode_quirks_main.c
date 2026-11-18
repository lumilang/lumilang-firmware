/* luminode_quirks DIR: each quirk document through luminode's stream reader in 16 modes (piece sizes, document or state, pack_points), one line per 50: how many
 * were accepted and a digest of every outcome. luminode_quirks.golden holds what LwJSON's reader gave; the tokenizer must match. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "luminode.h"

static uint64_t fold(uint64_t h, const void *p, size_t n)
{
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *) p)[i]) * 1099511628211ULL;
    return h;
}

static uint64_t outcome(const char *text, size_t len, size_t piece, int document, int pack, int *ok)
{
    uint64_t h = 1469598103934665603ULL;
    luminode_pack_points = pack;
    luminode_stream_t *s = luminode_stream_new();
    if (document) luminode_stream_document(s);
    if (!piece) piece = len ? len : 1;
    for (size_t i = 0; i < len; i += piece)
        if (!luminode_stream_feed(s, text + i, len - i < piece ? len - i : piece)) break;
    luminode_err_t e = LUMINODE_OK;
    luminode_pos_t at = {0};
    luminode_doc_t *d = luminode_stream_finish_at(s, &e, &at);
    unsigned fields[5] = { (unsigned) e, at.line, at.col, (unsigned) at.offset, d ? d->n : 0u };
    h = fold(h, fields, sizeof fields);
    *ok = d != NULL;
    if (d) {
        for (unsigned i = 0; i < d->n; i++) h = fold(h, luminode_at(d, (uint16_t) i), sizeof(luminode_t));
        for (unsigned i = 0; i < d->n_unknown; i++) h = fold(h, &d->unknown[i], sizeof d->unknown[i]);
        for (unsigned i = 0; i < d->text_len; i++) { char c = *luminode_pool_at(d, (uint16_t) i); h = fold(h, &c, 1); }
        luminode_free(d);
    }
    return h;
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *) a, *(char *const *) b); }

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    DIR *dir = opendir(argv[1]);
    if (!dir) return 2;
    char *names[20000];
    int n = 0;
    for (struct dirent *e; (e = readdir(dir)) && n < 20000;)
        if (e->d_name[0] == 'q') names[n++] = strdup(e->d_name);
    closedir(dir);
    qsort(names, (size_t) n, sizeof *names, by_name);
    static const size_t PIECES[] = { 0, 1, 7, 640 };
    uint64_t group = 0;
    unsigned accepted = 0, count = 0;
    for (int i = 0; i < n; i++) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", argv[1], names[i]);
        FILE *f = fopen(path, "rb");
        if (!f) return 2;
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *text = malloc((size_t) len + 1);
        if (fread(text, 1, (size_t) len, f) != (size_t) len) return 2;
        fclose(f);
        for (unsigned p = 0; p < 4; p++)
            for (int document = 0; document < 2; document++)
                for (int pack = 0; pack < 2; pack++) {
                    int ok;
                    uint64_t h = outcome(text, (size_t) len, PIECES[p], document, pack, &ok);
                    group = fold(group, &h, sizeof h);
                    accepted += (unsigned) ok;
                }
        free(text);
        if (++count == 50 || i == n - 1) {
            printf("%05d %u %016llx\n", i, accepted, (unsigned long long) group);
            group = 0; accepted = 0; count = 0;
        }
    }
    for (int i = 0; i < n; i++) free(names[i]);
    return 0;
}
