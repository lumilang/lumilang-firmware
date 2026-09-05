/*
 * The parser and the accessors. `fval.h` carries the design and the reasons;
 * this file carries the mechanism and the places it is easy to get wrong.
 *
 * @req CAP-3
 */
#include "fval.h"

#include <stdlib.h>
#include <string.h>

/* One value. Twelve bytes on a 32-bit target and on a 64-bit host alike -
 * there is not a pointer in it, which is the point: this is the structure
 * whose size a host measurement is allowed to speak for.
 *
 * `len` is the decoded length of a string and the child count of a container,
 * because a walk that has to count children is a walk, and `fval_size()` is
 * asked seven times in `lumilang.c` for every `cJSON_GetArraySize`. `depth` is
 * free - without it the struct pads from 11 to 12 anyway - and it is what
 * lets a dump indent and a checker assert the nesting cap held. */
typedef struct {
    uint16_t key;      /* offset of the member's name in the text, 0 = none */
    uint16_t val;      /* offset of the value's own first byte              */
    uint16_t kid;      /* first child, or FVAL_NONE                         */
    uint16_t sib;      /* next sibling, or FVAL_NONE                        */
    uint16_t len;      /* string length, or child count                     */
    uint8_t  type;     /* fval_type_t                                       */
    uint8_t  depth;    /* 0 at the root                                     */
} node_t;

struct fval_doc {
    node_t  *n;        /* [0] is the FVAL_NONE sentinel and is never read   */
    char    *text;     /* owned; punched                                    */
    uint16_t count;    /* nodes in use, including the sentinel              */
    uint16_t strings;  /* string values plus member names                   */
    size_t   text_len; /* as it arrived                                     */
    uint64_t hash;     /* of the text as it arrived                         */
};

/* ------------------------------------------------------------- parsing --- */

/* Everything the recursive descent needs to carry, in one place so the
 * recursion passes one pointer. `dry` is what makes the counting pass and the
 * filling pass the same code: in the counting pass nothing is written and
 * nothing is punched, so the count cannot disagree with the fill.
 *
 * `w` is separate from `p` for one reason and it is the whole of the in-place
 * trick: an escape decodes to fewer bytes than it occupies, so the write
 * pointer falls behind the read pointer inside a string and the NUL that
 * terminates it lands on or before the closing quote it replaces. */
typedef struct {
    char       *base;   /* text[0], so an offset is p - base                */
    char       *p;      /* read cursor; the buffer is ours, so not const    */
    fval_doc_t *d;
    node_t      sink;   /* where the counting pass's writes go              */
    uint32_t    count;  /* values seen, including the sentinel at 0         */
    uint32_t    strings;
    int         depth;
    bool        dry;
    bool        bad;
} scan_t;

static bool parse_value(scan_t *s, fval_t *out, uint16_t keyoff);

static void skip_ws(scan_t *s)
{
    while (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r') s->p++;
}

/* Claim the next node. In the dry pass this only counts, so `parse_value()`
 * writes through a handle that is valid in both passes and meaningful in one.
 *
 * `count` is NODES INCLUDING THE INDEX-0 SENTINEL, so the number of values
 * claimed so far is `count - 1` and the ceiling has to be written that way.
 * It did not used to be: this test read `count > FVAL_MAX_VALUES` and
 * `fval_parse()` read the same, which meant the two agreed here and disagreed
 * there - `claim()` would hand out the FVAL_MAX_VALUES'th value and
 * `fval_parse()` would then refuse the document that contained it. Both sides
 * now count the same thing, which is the only way two accounting paths stay
 * agreed. */
static fval_t claim(scan_t *s)
{
    if (s->count - 1 >= FVAL_MAX_VALUES) { s->bad = true; return FVAL_NONE; }
    fval_t v = (fval_t) s->count++;
    if (!s->dry) memset(&s->d->n[v], 0, sizeof(node_t));
    return v;
}

/* The node a handle names - or, in the counting pass, a scratch node that
 * nothing reads. That is what lets `parse_value()` be written once: it always
 * has somewhere to write, and only one of the two passes keeps it. The sink
 * lives in the scan rather than in a `static`, so two documents could be
 * parsed at once without one clearing the other's. */
static node_t *at(scan_t *s, fval_t v)
{
    if (s->dry || !v) return &s->sink;
    return &s->d->n[v];
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* One `\uXXXX`, or a surrogate pair, written as UTF-8. Returns the bytes
 * written, or -1. `s->p` is left after the last hex digit consumed.
 *
 * An unpaired surrogate is refused rather than passed through as CESU-8,
 * because the only consumer of these bytes is LVGL's text renderer and a lone
 * surrogate is not something it can draw. cJSON substitutes U+FFFD for some
 * of these; the test states where the two differ instead of pretending they
 * do not. */
static int utf8_escape(scan_t *s, char *w)
{
    unsigned cp = 0;
    for (int i = 0; i < 4; i++) {
        int h = hexval(s->p[i]);
        if (h < 0) return -1;
        cp = cp * 16u + (unsigned) h;
    }
    s->p += 4;
    if (cp >= 0xDC00u && cp <= 0xDFFFu) return -1;          /* a low half first */
    if (cp >= 0xD800u && cp <= 0xDBFFu) {
        if (s->p[0] != '\\' || s->p[1] != 'u') return -1;
        unsigned lo = 0;
        for (int i = 0; i < 4; i++) {
            int h = hexval(s->p[2 + i]);
            if (h < 0) return -1;
            lo = lo * 16u + (unsigned) h;
        }
        if (lo < 0xDC00u || lo > 0xDFFFu) return -1;
        s->p += 6;
        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
    }
    if (cp < 0x80u) { w[0] = (char) cp; return 1; }
    if (cp < 0x800u) {
        w[0] = (char) (0xC0u | (cp >> 6));
        w[1] = (char) (0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        w[0] = (char) (0xE0u | (cp >> 12));
        w[1] = (char) (0x80u | ((cp >> 6) & 0x3Fu));
        w[2] = (char) (0x80u | (cp & 0x3Fu));
        return 3;
    }
    w[0] = (char) (0xF0u | (cp >> 18));
    w[1] = (char) (0x80u | ((cp >> 12) & 0x3Fu));
    w[2] = (char) (0x80u | ((cp >> 6) & 0x3Fu));
    w[3] = (char) (0x80u | (cp & 0x3Fu));
    return 4;
}

/* A string literal, decoded in place. `s->p` is on the opening quote on the
 * way in and past the closing one on the way out. `*off` gets the offset of
 * the first decoded byte and `*len` its decoded length.
 *
 * A four-byte escape (`\uXXXX` -> at most 3 bytes, a surrogate pair's twelve
 * -> at most 4) never grows, so the write cursor never overtakes the read
 * cursor and the NUL always has the closing quote's byte to land on at worst.
 * That invariant is the reason nothing here is copied, and it is checked in
 * `panel/test/test_fval.c` rather than asserted here at a cost per string. */
static bool parse_string(scan_t *s, uint16_t *off, uint16_t *len)
{
    if (*s->p != '"') return false;
    s->p++;
    char *start = s->p;
    char *w = s->dry ? NULL : start;
    size_t nout = 0;                 /* decoded length, counted in both passes */

    for (;;) {
        unsigned char c = (unsigned char) *s->p;
        if (c == '"') { s->p++; break; }
        if (c == '\0') return false;            /* unterminated */
        if (c < 0x20) return false;             /* a raw control byte */
        if (c == '\\') {
            s->p++;
            char out[4];
            int n = 1;
            switch (*s->p) {
            case '"':  out[0] = '"';  s->p++; break;
            case '\\': out[0] = '\\'; s->p++; break;
            case '/':  out[0] = '/';  s->p++; break;
            case 'b':  out[0] = '\b'; s->p++; break;
            case 'f':  out[0] = '\f'; s->p++; break;
            case 'n':  out[0] = '\n'; s->p++; break;
            case 'r':  out[0] = '\r'; s->p++; break;
            case 't':  out[0] = '\t'; s->p++; break;
            case 'u':  s->p++; n = utf8_escape(s, out); break;
            default:   return false;
            }
            if (n < 0) return false;
            if (w) { memcpy(w, out, (size_t) n); w += n; }
            nout += (size_t) n;
            continue;
        }
        if (w) *w++ = (char) c;
        nout++;
        s->p++;
    }

    if (w) *w = '\0';
    *off = (uint16_t) (start - s->base);
    *len = (uint16_t) nout;
    s->strings++;
    return true;
}

/* JSON's number grammar, checked here rather than left to `strtod`: strtod
 * would accept `0x10`, `nan`, `+1` and a leading `.5`, none of which is JSON,
 * and a parser that accepts more than the format is a parser two
 * implementations can disagree about. What it does NOT do is convert - that
 * is `fval_num()`'s job, on the read that wants it. */
static bool parse_number(scan_t *s)
{
    if (*s->p == '-') s->p++;
    if (*s->p == '0') {
        s->p++;
    } else if (*s->p >= '1' && *s->p <= '9') {
        while (*s->p >= '0' && *s->p <= '9') s->p++;
    } else {
        return false;
    }
    if (*s->p == '.') {
        s->p++;
        if (*s->p < '0' || *s->p > '9') return false;
        while (*s->p >= '0' && *s->p <= '9') s->p++;
    }
    if (*s->p == 'e' || *s->p == 'E') {
        s->p++;
        if (*s->p == '+' || *s->p == '-') s->p++;
        if (*s->p < '0' || *s->p > '9') return false;
        while (*s->p >= '0' && *s->p <= '9') s->p++;
    }
    return true;
}

static bool lit(scan_t *s, const char *word)
{
    size_t n = strlen(word);
    if (strncmp(s->p, word, n)) return false;
    s->p += n;
    return true;
}

/* One value, and its children. `keyoff` is the offset of the member name that
 * introduced it, or 0 for an array element and for the root. */
static bool parse_value(scan_t *s, fval_t *out, uint16_t keyoff)
{
    if (s->depth >= FVAL_MAX_DEPTH) return false;

    skip_ws(s);
    fval_t self = claim(s);
    if (s->bad) return false;
    *out = self;

    uint16_t voff = (uint16_t) (s->p - s->base);
    node_t *me = at(s, self);
    me->key = keyoff;
    me->val = voff;
    me->depth = (uint8_t) s->depth;

    switch (*s->p) {
    case '{':
    case '[': {
        bool obj = (*s->p == '{');
        char closer = obj ? '}' : ']';
        s->p++;
        at(s, self)->type = obj ? LUMIV_OBJECT : LUMIV_ARRAY;

        fval_t prev = FVAL_NONE;
        int kids = 0;
        skip_ws(s);
        if (*s->p == closer) { s->p++; break; }
        for (;;) {
            skip_ws(s);
            uint16_t koff = 0, klen = 0;
            if (obj) {
                if (!parse_string(s, &koff, &klen)) return false;
                skip_ws(s);
                if (*s->p != ':') return false;
                s->p++;
            }
            s->depth++;
            fval_t kid = FVAL_NONE;
            bool ok = parse_value(s, &kid, koff);
            s->depth--;
            if (!ok) return false;

            /* Linked in after the child is parsed, because the child's own
             * subtree claims nodes and `self`'s node may not be written
             * before they are - the array is filled front to back and a
             * pointer into it would be a pointer that moves. Indices do not
             * have that problem, which is the second reason they are
             * indices. */
            if (prev) at(s, prev)->sib = kid;
            else      at(s, self)->kid = kid;
            prev = kid;
            kids++;

            skip_ws(s);
            if (*s->p == ',') { s->p++; continue; }
            if (*s->p == closer) { s->p++; break; }
            return false;
        }
        at(s, self)->len = (uint16_t) kids;
        break;
    }
    case '"': {
        uint16_t off = 0, len = 0;
        if (!parse_string(s, &off, &len)) return false;
        node_t *n = at(s, self);
        n->type = LUMIV_STRING;
        n->val = off;
        n->len = len;
        break;
    }
    case 't': if (!lit(s, "true"))  return false; at(s, self)->type = LUMIV_TRUE;  break;
    case 'f': if (!lit(s, "false")) return false; at(s, self)->type = LUMIV_FALSE; break;
    case 'n': if (!lit(s, "null"))  return false; at(s, self)->type = LUMIV_NULL;  break;
    default:
        if (!parse_number(s)) return false;
        at(s, self)->type = LUMIV_NUMBER;
        break;
    }
    return true;
}

/* FNV-1a, over the text as it arrived. Not a checksum for storage and not a
 * security property: it exists so a caller can ask "same document?" once the
 * in-place parse has taken `strcmp` away. `fval.h` says what that costs. */
static uint64_t fnv1a(const char *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char) p[i];
        h *= 1099511628211ull;
    }
    return h;
}

fval_doc_t *fval_parse(char *text)
{
    if (!text) return NULL;
    size_t len = strlen(text);
    if (len > FVAL_MAX_TEXT) return NULL;

    /* Pass one: how many values, and is it JSON at all. Nothing is written
     * and nothing is punched, so a document that turns out to be malformed
     * costs one scan and no allocation - and the count that survives is
     * exact, because pass two is this same function. */
    scan_t s = { .base = text, .p = text, .dry = true, .count = 1 };
    fval_t root = FVAL_NONE;
    if (!parse_value(&s, &root, 0)) return NULL;
    skip_ws(&s);
    if (*s.p != '\0') return NULL;                  /* trailing garbage */
    /* In values, not nodes - see claim(). One value is the minimum a document
     * can be (a bare `1` is legal JSON), and FVAL_MAX_VALUES is the most a
     * uint16_t handle can name. */
    uint32_t values = s.count - 1;
    if (values < 1 || values > FVAL_MAX_VALUES) return NULL;

    fval_doc_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->n = calloc(s.count, sizeof(node_t));
    if (!d->n) { free(d); return NULL; }

    d->text = text;
    d->text_len = len;
    d->hash = fnv1a(text, len);
    d->count = (uint16_t) s.count;
    d->strings = (uint16_t) s.strings;

    /* Pass two, over the same bytes, now writing. It cannot fail where pass
     * one succeeded - same input, same code - and if it ever did, the
     * document is refused rather than half-built. */
    scan_t f = { .base = text, .p = text, .d = d, .dry = false, .count = 1 };
    root = FVAL_NONE;
    if (!parse_value(&f, &root, 0) || root != 1 || f.count != s.count) {
        free(d->n);
        free(d);
        return NULL;
    }
    return d;
}

void fval_free(fval_doc_t *d)
{
    if (!d) return;
    free(d->n);
    free(d->text);
    free(d);
}

/* ----------------------------------------------------------- accessors --- */

/* Every accessor goes through this, so an out-of-range or zero handle is one
 * NULL check in one place rather than a rule callers have to keep. */
static const node_t *get(const fval_doc_t *d, fval_t v)
{
    if (!d || !v || v >= d->count) return NULL;
    return &d->n[v];
}

fval_t fval_root(const fval_doc_t *d) { return d ? (fval_t) 1 : FVAL_NONE; }

fval_type_t fval_type(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    return n ? (fval_type_t) n->type : LUMIV_NONE;
}

fval_t fval_first(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    return n ? n->kid : FVAL_NONE;
}

fval_t fval_next(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    return n ? n->sib : FVAL_NONE;
}

int fval_size(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    if (!n || (n->type != LUMIV_OBJECT && n->type != LUMIV_ARRAY)) return 0;
    return n->len;
}

fval_t fval_get(const fval_doc_t *d, fval_t v, const char *key)
{
    const node_t *n = get(d, v);
    if (!n || n->type != LUMIV_OBJECT || !key) return FVAL_NONE;
    for (fval_t k = n->kid; k; k = d->n[k].sib) {
        if (!strcmp(d->text + d->n[k].key, key)) return k;
    }
    return FVAL_NONE;
}

fval_t fval_at(const fval_doc_t *d, fval_t v, int i)
{
    const node_t *n = get(d, v);
    if (!n || i < 0) return FVAL_NONE;
    fval_t k = n->kid;
    while (k && i--) k = d->n[k].sib;
    return k;
}

const char *fval_str(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    return (n && n->type == LUMIV_STRING) ? d->text + n->val : NULL;
}

int fval_strlen(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    return (n && n->type == LUMIV_STRING) ? n->len : 0;
}

double fval_num(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    if (!n || n->type != LUMIV_NUMBER) return 0.0;
    return strtod(d->text + n->val, NULL);
}

const char *fval_name(const fval_doc_t *d, fval_t v)
{
    const node_t *n = get(d, v);
    return (n && n->key) ? d->text + n->key : NULL;
}

/* ------------------------------------------------------- what it holds --- */

size_t fval_bytes(const fval_doc_t *d)
{
    if (!d) return 0;
    return (size_t) d->count * sizeof(node_t) + d->text_len + 1;
}

int      fval_values(const fval_doc_t *d)  { return d ? d->count - 1 : 0; }
int      fval_strings(const fval_doc_t *d) { return d ? d->strings : 0; }
size_t   fval_text_len(const fval_doc_t *d)  { return d ? d->text_len : 0; }
uint64_t fval_text_hash(const fval_doc_t *d) { return d ? d->hash : 0; }
