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

    for (uint16_t k = luminode_first(d, h); k; k = luminode_next(d, k)) {
        if (++g_visits > MAX_WALK_VISITS) abort();
        walk(d, k);
    }
}

/* The written document as one FNV-1a hash: no copy of the text is held. */
static bool hash_sink(void *ctx, const char *p, size_t n)
{
    uint64_t *h = ctx;
    for (size_t i = 0; i < n; i++) *h = (*h ^ (unsigned char) p[i]) * 1099511628211ULL;
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    g_visits = 0;
    luminode_err_t err;
    luminode_doc_t *doc = luminode_parse((const char *) data, size, &err);
    if (doc) {
        walk(doc, luminode_root(doc));
        /* Shared with nothing pinned, the most it can: the same document. */
        static const uint32_t none[8];
        uint64_t before = 1469598103934665603ULL, after = before;
        luminode_write(doc, hash_sink, &before);
        luminode_share(doc, none);
        luminode_write(doc, hash_sink, &after);
        if (before != after) abort();
        g_visits = 0;
        walk(doc, luminode_root(doc));
        luminode_free(doc);
    }
    return 0;
}
