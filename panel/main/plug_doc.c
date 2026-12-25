/*
 * plug_doc - plug.h's document reader, backed by luminode's stream: the pieces
 * are parsed as they pass and fingerprinted the way lumilang.c fingerprints a
 * text, and nothing of the text is kept. A document may come as a bundle of
 * one entry, held whole and inflated through a window into the same parse.
 *
 * @req CAP-6 @req FMT-34
 */
#include <stdlib.h>
#include <string.h>

#include "lumilang_imath.h"
#include "lumilang_json.h"
#include "luminode.h"
#include "plug.h"
#include "plug_bundle.h"
#include "plug_doc.h"

_Static_assert(LUMINODE_HEAP_RESERVE == PLUG_HEAP_RESERVE, "one reserve, stated twice for two include graphs");


struct plug_doc_reader {
    luminode_stream_t *s;
    uint64_t        fp;
    size_t          len;   /* of the text parsed: a bundle's decoded bytes */
    bool            document;
    uint8_t        *bundle;   /* a document sent as a bundle, held until it is whole; NULL when it found no memory */
    size_t          bundle_len, bundle_room;
};

struct plug_doc {
    luminode_doc_t *doc;
    uint64_t     fp;
    size_t       len;
};

/* COLD: once or a few times per document, so -Os on an -O2 board. */
#define COLD __attribute__((cold))

static COLD plug_doc_reader_t *begin(bool document)
{
    plug_doc_reader_t *r = luminode_mem_zero(1, sizeof *r, true);   /* the parser's rule @req DEV-24 */
    if (!r || !(r->s = luminode_stream_new())) { free(r); return NULL; }
    r->fp = LUMILANG_FNV64_BASIS;   /* lumilang.c's document identity */
    r->document = document;
    if (document) luminode_stream_document(r->s);   /* @req FMT-29 */
    return r;
}

static bool parse(void *context, const char *text, size_t length)
{
    plug_doc_reader_t *reader = context;
    reader->fp = lumilang_fnv64(reader->fp, text, length);
    reader->len += length;
    return luminode_stream_feed(reader->s, text, length);
}

/* Room for `whole` bytes of the bundle, or for all its first piece `p` declares: growing by the piece would hold it
 * twice. Refused, nothing is held and `bundle_len` is the length that was. */
static COLD bool make_room(plug_doc_reader_t *r, const char *p, size_t n, size_t whole)
{
    uint32_t declared = 0;
    if (!r->bundle_len && n >= LUMIBUNDLE_HEADER) memcpy(&declared, p + 8, sizeof declared);
    if (whole < declared) whole = declared;
    uint8_t *grown = whole <= PLUG_BUNDLE_JOINED_MAX ? luminode_mem(r->bundle, whole, true) : NULL;
    if (!grown) {
        free(r->bundle);
        r->bundle_len = whole;
    }
    r->bundle = grown;
    r->bundle_room = whole;
    return grown;
}

/* JSON never starts with the bundle's `F`, so a document's first byte says which it is. @req FMT-34 */
static COLD bool feed(plug_doc_reader_t *r, const char *p, size_t n)
{
    bool opens = PLUG_BUNDLE_OPENS && r->document && !r->len && n && p[0] == LUMIBUNDLE_MAGIC[0];
    if (!r->bundle_len && !opens) return parse(r, p, n);
    size_t whole = r->bundle_len + n;
    if (whole > r->bundle_room && !make_room(r, p, n, whole)) return false;
    memcpy(r->bundle + r->bundle_len, p, n);
    r->bundle_len = whole;
    return true;
}

static const char *why_of(luminode_err_t e)
{
    static const char *const names[] = {
        [LUMINODE_OK] = "parse",
        [LUMINODE_E_SYNTAX] = "parse",
        [LUMINODE_E_TOO_BIG] = "too_large",
        [LUMINODE_E_TOO_DEEP] = "too_deep",
        [LUMINODE_E_NOMEM] = "no_memory",
        [LUMINODE_E_DUPLICATE] = "duplicate_key",   /* @req SEC-7 */
        [LUMINODE_E_OLD_FORM] = "old_value_form",   /* @req FMT-29 */
    };
    return names[(unsigned) e < sizeof names / sizeof *names ? e : LUMINODE_OK];
}

/* `d` wrapped, or NULL with `err` saying why it is not there. */
static COLD plug_doc_t *wrapped(luminode_doc_t *d, uint64_t fp, size_t len, luminode_err_t e, luminode_pos_t at,
                           plug_doc_err_t *err)
{
    plug_doc_t *doc = d ? luminode_mem(NULL, sizeof *doc, true) : NULL;
    if (doc) {
        *doc = (plug_doc_t) { d, fp, len };
        return doc;
    }
    if (d) {
        luminode_free(d);
        e = LUMINODE_E_NOMEM;
        at = (luminode_pos_t) { 0, 0, 0 };
    }
    *err = (plug_doc_err_t) { why_of(e), at.line, at.col };
    return NULL;
}

static COLD plug_doc_t *end(plug_doc_reader_t *r, plug_doc_err_t *err)
{
    luminode_err_t e = LUMINODE_OK;
    luminode_pos_t at;
    lumibundle_err_t bundle = LUMIBUNDLE_OK;
    if (r->bundle_len) bundle = lumibundle_pour(r->bundle, r->bundle_len, lumibundle_port_ops(), PLUG_BUNDLE_JOINED_MAX, parse, r);
    free(r->bundle);
    luminode_doc_t *d = luminode_stream_finish_at(r->s, &e, &at);
    plug_doc_t *doc = NULL;
    if (bundle == LUMIBUNDLE_OK || bundle == LUMIBUNDLE_ERR_REFUSED) {   /* refused: the parse's own error says why */
        doc = wrapped(d, r->fp, r->len, e, at, err);
    } else {
        luminode_free(d);   /* plug.c hands `err` in as no_memory: err_or() */
        if (bundle != LUMIBUNDLE_ERR_SPACE) err->why = bundle == LUMIBUNDLE_ERR_LIMIT ? why_of(LUMINODE_E_TOO_BIG) : "bundle_corrupt";
    }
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

static plug_doc_t *merge(const plug_doc_t *base, const plug_doc_t *over, bool keep_nulls,
                         plug_doc_err_t *err)
{
    luminode_err_t e = LUMINODE_OK;
    luminode_doc_t *d = luminode_merge(base ? base->doc : NULL, over ? over->doc : NULL, keep_nulls, &e);
    size_t len = (base ? base->len : 0) + (over ? over->len : 0);
    return wrapped(d, 0, len, e, (luminode_pos_t) { 0, 0, 0 }, err);   /* a state: no document identity */
}

static plug_doc_t *prefixed(const plug_doc_t *doc, const char *name, plug_doc_err_t *error)
{
    luminode_err_t code = LUMINODE_OK;
    luminode_doc_t *tree = luminode_prefixed(doc->doc, name, &code);
    return wrapped(tree, 0, doc->len, code, (luminode_pos_t) { 0, 0, 0 }, error);
}

static bool state_fits(const plug_doc_t *doc)
{
    return luminode_tree_bytes(doc->doc) <= LUMILANG_STATE_MAX_BYTES;
}

static bool json(const plug_doc_t *doc, plug_sink_fn sink, void *ctx)
{
    return luminode_write(doc->doc, sink, ctx);
}

/* A build without the renderer (tier 1's text documents) applies and stamps nothing; lumilang.c's are the real ones. */
__attribute__((weak)) bool lumilang_stamp_admit(const struct luminode_doc *msg) { (void) msg; return true; }
__attribute__((weak)) unsigned lumilang_stamp_emit(const char *from, char *origin) { (void) from; (void) origin; return 0; }

static bool admit(const plug_doc_t *msg)
{
    return !msg || lumilang_stamp_admit(msg->doc);
}

const plug_doc_ops_t plug_doc_luminode_ops = { begin, feed, end, free_doc, name, bytes, merge, json, admit,
                                            lumilang_stamp_emit, prefixed, state_fits,
                                            lumilang_json_escape };

uint64_t plug_doc_fingerprint(const plug_doc_t *doc)
{
    return doc ? doc->fp : 0;
}

luminode_doc_t *plug_doc_unwrap(plug_doc_t *doc, uint64_t *fp, size_t *len)
{
    luminode_doc_t *d = doc->doc;
    *fp = doc->fp;
    *len = doc->len;
    free(doc);
    return d;
}

