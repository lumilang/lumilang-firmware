/*
 * plug_doc - plug.h's document reader, backed by luminode's stream: the pieces
 * are parsed as they pass and fingerprinted the way lumilang.c fingerprints a
 * text, and nothing of the text is kept.
 *
 * @req CAP-6
 */
#include <stdlib.h>
#include <string.h>

#include "luminode.h"
#include "plug.h"
#include "plug_doc.h"

#define FNV_BASIS 1469598103934665603ULL   /* lumilang.c's document identity */
#define FNV_PRIME 1099511628211ULL

struct plug_doc_reader {
    luminode_stream_t *s;
    uint64_t        fp;
    size_t          len;
};

struct plug_doc {
    luminode_doc_t *doc;
    uint64_t     fp;
    size_t       len;
};

static plug_doc_reader_t *begin(size_t max_bytes)
{
    plug_doc_reader_t *r = calloc(1, sizeof *r);
    luminode_limits_t lim = { .text = (unsigned) (max_bytes < LUMINODE_MAX_TEXT ? max_bytes : LUMINODE_MAX_TEXT) };
    if (r && !(r->s = luminode_stream_new(&lim))) { free(r); return NULL; }
    if (r) r->fp = FNV_BASIS;
    return r;
}

static bool feed(plug_doc_reader_t *r, const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) r->fp = (r->fp ^ (unsigned char) p[i]) * FNV_PRIME;
    r->len += n;
    return luminode_stream_feed(r->s, p, n);
}

static const char *why_of(luminode_err_t e)
{
    switch (e) {
    case LUMINODE_E_TOO_BIG:  return "too_large";
    case LUMINODE_E_TOO_DEEP: return "too_deep";
    case LUMINODE_E_NOMEM:    return "no_memory";
    default:               return "parse";
    }
}

static plug_doc_t *end(plug_doc_reader_t *r, const char **why)
{
    luminode_err_t e = LUMINODE_OK;
    luminode_doc_t *d = luminode_stream_finish(r->s, &e);
    plug_doc_t *doc = d ? malloc(sizeof *doc) : NULL;
    if (doc) *doc = (plug_doc_t) { d, r->fp, r->len };
    else { luminode_free(d); *why = d ? "no_memory" : why_of(e); }
    free(r);
    return doc;
}

static void free_doc(plug_doc_t *doc)
{
    luminode_free(doc->doc);
    free(doc);
}

static bool name(const plug_doc_t *doc, char *buf, size_t n)
{
    uint16_t id = luminode_get(doc->doc, luminode_root(doc->doc), LUMIK_ID);
    return id && luminode_str_copy(doc->doc, id, buf, n) >= 0;
}

static size_t bytes(const plug_doc_t *doc)
{
    return doc->len;
}

const plug_doc_ops_t plug_doc_luminode_ops = { begin, feed, end, free_doc, name, bytes };

luminode_doc_t *plug_doc_unwrap(plug_doc_t *doc, uint64_t *fp, size_t *len)
{
    luminode_doc_t *d = doc->doc;
    *fp = doc->fp;
    *len = doc->len;
    free(doc);
    return d;
}

