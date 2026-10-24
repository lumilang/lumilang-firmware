/*
 * libFuzzer harness for luminode_parse() - the lumilang document parser that
 * reads bytes from the store today and, per work landing alongside this,
 * potentially from anyone who can publish to a board's MQTT topics
 * (issue #258).
 *
 * @req FMT-2
 * @req CAP-3
 * @req SEC-2
 *
 * This calls the real luminode_parse() with nothing mocked, then walks the
 * whole resulting document through every accessor luminode.h exposes -
 * luminode_span(), luminode_key_span(), luminode_get(), luminode_len(), and the two
 * copying functions luminode_str_copy()/luminode_key_copy() - so a bug reachable
 * only through an accessor, not through luminode_parse() alone, is still
 * exercised on every input.
 *
 * The walk also answers one of #258's own questions empirically: "can a
 * document produce a cycle or an out-of-range child/sibling link in the
 * flat node array?" A well-formed document can never make the walk visit
 * more nodes than luminode_parse() allocated (bounded by LUMINODE_MAX_NODES,
 * 65534); if it ever does, that is a cycle, and this aborts deliberately
 * so libFuzzer reports it as a crash rather than a silent hang.
 *
 * Build and run:
 *
 *     python3 panel/test/fuzz_luminode.py                    # default budget
 *     python3 panel/test/fuzz_luminode.py --runs 5000000
 *     python3 panel/test/fuzz_luminode.py --where             # print the plan
 *
 * Needs clang (libFuzzer + ASan + UBSan); see fuzz_luminode.py's own docstring
 * if it is not on PATH.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "luminode.h"

/* Comfortably above LUMINODE_MAX_NODES (65534): the walk can never legitimately
 * visit more nodes than that, so exceeding this is proof of a cycle. */
#define MAX_WALK_VISITS 200000u

static unsigned g_visits;

static void walk(const luminode_doc_t *d, uint16_t h)
{
    if (h == 0) return;
    if (++g_visits > MAX_WALK_VISITS) abort();

    unsigned len;
    luminode_span(d, h, &len);
    unsigned klen;
    luminode_key_span(d, h, &klen);

    char buf[512];
    luminode_str_copy(d, h, buf, sizeof buf);
    luminode_key_copy(d, h, buf, sizeof buf);

    /* Round-trip luminode_get(): every child should be findable by its own
     * key from the parent, when it has a named key. */
    if (luminode_type(d, h) == LUMIN_OBJECT) {
        for (uint16_t k = luminode_first(d, h); k; k = luminode_next(d, k)) {
            if (luminode_key(d, k) > LUMIK_UNKNOWN)
                luminode_get(d, h, luminode_key(d, k));
        }
    }
    luminode_len(d, h);
    uint16_t px, py;
    for (unsigned k = 0, pairs = luminode_packed(d, h) ? luminode_packed_len(d, h) : 0; k < pairs; k++)
        luminode_packed_pair(d, h, k, &px, &py);

    for (uint16_t k = luminode_first(d, h); k; k = luminode_next(d, k)) {
        if (++g_visits > MAX_WALK_VISITS) abort();
        walk(d, k);
    }
}

/* Room for any written document: LUMINODE_MAX_NODES nodes of a few bytes each, and the pool. */
#define WRITTEN_MAX (1u << 21)
typedef struct { char *p; size_t n; } text_t;

static bool keep(void *ctx, const char *p, size_t n)
{
    text_t *t = ctx;
    if (n > WRITTEN_MAX - t->n) return false;
    memcpy(t->p + t->n, p, n);
    t->n += n;
    return true;
}

/* A written document, parsed again, writes the same text. */
static void writes_back_the_same(const luminode_doc_t *doc)
{
    static char a[WRITTEN_MAX], b[WRITTEN_MAX];
    text_t once = { a, 0 }, twice = { b, 0 };
    luminode_err_t err;
    if (!luminode_write(doc, keep, &once)) abort();
    luminode_doc_t *back = luminode_parse(a, once.n, &err);
    if (!back || !luminode_write(back, keep, &twice) || once.n != twice.n || memcmp(a, b, once.n)) abort();
    luminode_free(back);
}

/* MQTT hands a document over in pieces (plug_doc.c): cut anywhere, it must parse or refuse as one whole parse does. */
static void pieces_agree(const uint8_t *data, size_t size, const luminode_doc_t *whole, luminode_err_t whole_error)
{
    luminode_stream_t *stream = luminode_stream_new();
    if (!stream) return;
    uint32_t cut = 2166136261u ^ (uint32_t) size;
    for (size_t index = 0; index < size && index < 16; index++) cut = (cut ^ data[index]) * 16777619u;
    for (size_t at = 0; at < size;) {
        cut ^= cut << 13, cut ^= cut >> 17, cut ^= cut << 5;
        size_t length = 1 + (cut & 63u);
        if (length > size - at) length = size - at;
        luminode_stream_feed(stream, (const char *) data + at, length);
        at += length;
    }
    luminode_err_t error = LUMINODE_OK;
    luminode_doc_t *doc = luminode_stream_finish(stream, &error);
    if (!doc != !whole || (!doc && error != whole_error)) abort();
    if (doc) {
        static char whole_text[WRITTEN_MAX], pieces_text[WRITTEN_MAX];
        text_t one = { whole_text, 0 }, cut_up = { pieces_text, 0 };
        if (!luminode_write(whole, keep, &one) || !luminode_write(doc, keep, &cut_up) || one.n != cut_up.n ||
            memcmp(whole_text, pieces_text, one.n)) abort();
    }
    luminode_free(doc);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    g_visits = 0;
    luminode_pack_points = true;   /* as the panel parses: `points` coordinates are held and packed while read */
    luminode_err_t error = LUMINODE_OK;
    luminode_doc_t *doc = luminode_parse((const char *) data, size, &error);
    if (doc) {
        walk(doc, luminode_root(doc));
        writes_back_the_same(doc);
    }
    pieces_agree(data, size, doc, error);
    luminode_free(doc);
    return 0;
}
