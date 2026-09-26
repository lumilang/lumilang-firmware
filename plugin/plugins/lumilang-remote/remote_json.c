/* @req PLG-94 */
#include "remote_json.h"

#include <stdlib.h>
#include <string.h>

#define RJ_DEPTH 32

typedef struct {
    const char *k, *v;
    size_t      klen, vlen;
} member_t;

static const char *ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

static const char *skip_str(const char *p, const char *e)
{
    for (p++; p < e; p++) {
        if (*p == '\\') {
            p++;
        } else if (*p == '"') {
            return p + 1;
        }
    }
    return NULL;
}

static const char *skip_val(const char *p, const char *e, int depth);

/* `"key":`, to just past the colon. */
static const char *skip_key(const char *p, const char *e)
{
    p = (p < e && *p == '"') ? skip_str(p, e) : NULL;
    p = p ? ws(p, e) : NULL;
    return p && p < e && *p == ':' ? p + 1 : NULL;
}

/* After an object's or array's opening bracket; `obj` reads `"key":` first. */
static const char *skip_items(const char *p, const char *e, bool obj, int depth)
{
    char close = obj ? '}' : ']';
    p = ws(p, e);
    if (p < e && *p == close) {
        return p + 1;
    }
    for (;;) {
        p = obj ? skip_key(p, e) : p;
        p = p ? skip_val(p, e, depth + 1) : NULL;
        p = p ? ws(p, e) : NULL;
        if (!p || p >= e) {
            return NULL;
        }
        if (*p == close) {
            return p + 1;
        }
        if (*p != ',') {
            return NULL;
        }
        p = ws(p + 1, e);
    }
}

static const char *skip_val(const char *p, const char *e, int depth)
{
    p = ws(p, e);
    if (p >= e || depth > RJ_DEPTH) {
        return NULL;
    }
    if (*p == '"') {
        return skip_str(p, e);
    }
    if (*p == '{' || *p == '[') {
        return skip_items(p + 1, e, *p == '{', depth);
    }
    const char *s = p;
    while (p < e && ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') ||
                     (*p >= 'A' && *p <= 'Z') || strchr("+-.", *p))) {
        p++;
    }
    return p > s ? p : NULL;
}

/* Calls `fn` per top-level member; false when `t` is not one whole object. */
static bool each_member(const char *t, bool (*fn)(const member_t *, void *),
                        void *ctx)
{
    const char *e = t + strlen(t);
    const char *p = ws(t, e);
    const char *end = skip_val(p, e, 0);
    if (!end || *p != '{' || ws(end, e) != e) {
        return false;
    }
    p = ws(p + 1, e);
    while (*p == '"') {
        member_t m = { .k = p };
        p = skip_str(p, e);
        m.klen = (size_t) (p - m.k);
        p = ws(ws(p, e) + 1, e);
        m.v = p;
        p = skip_val(p, e, 1);
        m.vlen = (size_t) (p - m.v);
        if (fn && !fn(&m, ctx)) {
            break;
        }
        p = ws(p, e);
        p = *p == ',' ? ws(p + 1, e) : p;
    }
    return true;
}

typedef struct {
    const member_t *want;
    member_t        got;   /* a copy: each_member's own member dies with it */
    bool            found;
} find_t;

static bool find_key(const member_t *m, void *ctx)
{
    find_t *f = ctx;
    if (m->klen == f->want->klen && !memcmp(m->k, f->want->k, m->klen)) {
        f->found = true;
        f->got = *m;
        return false;
    }
    return true;
}

typedef struct {
    char       *out;
    size_t      at;
    const char *patch;     /* members of base are dropped when patch has them */
} merge_t;

static void append(merge_t *g, const member_t *m)
{
    if (g->at > 1) {
        g->out[g->at++] = ',';
    }
    memcpy(g->out + g->at, m->k, m->klen);
    g->at += m->klen;
    g->out[g->at++] = ':';
    memcpy(g->out + g->at, m->v, m->vlen);
    g->at += m->vlen;
}

static bool keep_base(const member_t *m, void *ctx)
{
    merge_t *g = ctx;
    find_t f = { .want = m };
    each_member(g->patch, find_key, &f);
    if (!f.found) {
        append(g, m);
    }
    return true;
}

static bool add_patch(const member_t *m, void *ctx)
{
    if (!(m->vlen == 4 && !memcmp(m->v, "null", 4))) {
        append(ctx, m);
    }
    return true;
}

char *rj_merge(const char *base, const char *patch)
{
    base = base ? base : "{}";
    patch = patch ? patch : "{}";
    if (!each_member(base, NULL, NULL) || !each_member(patch, NULL, NULL)) {
        return NULL;
    }
    merge_t g = { .out = malloc(strlen(base) + strlen(patch) + 3), .at = 1,
                  .patch = patch };
    if (!g.out) {
        return NULL;
    }
    g.out[0] = '{';
    each_member(base, keep_base, &g);
    each_member(patch, add_patch, &g);
    g.out[g.at++] = '}';
    g.out[g.at] = '\0';
    return g.out;
}

bool rj_string(const char *obj, const char *key, char *out, size_t n)
{
    char quoted[40];
    size_t kl = strlen(key);
    if (!obj || kl + 3 > sizeof(quoted) || n == 0) {
        return false;
    }
    quoted[0] = '"';
    memcpy(quoted + 1, key, kl);
    quoted[kl + 1] = '"';
    member_t want = { .k = quoted, .klen = kl + 2 };
    find_t f = { .want = &want };
    if (!each_member(obj, find_key, &f) || !f.found || f.got.vlen < 2 ||
        f.got.v[0] != '"' || f.got.vlen - 2 >= n) {
        return false;
    }
    memcpy(out, f.got.v + 1, f.got.vlen - 2);
    out[f.got.vlen - 2] = '\0';
    return true;
}
