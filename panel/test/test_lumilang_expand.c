/*
 * UI-58 - a component written out once per instance, scoped by its id.
 *
 *     python3 panel/test/test_lumilang_expand.py
 *
 * `expand FILE...` prints each document written out, for the Python side to
 * hold against @lumilang/check's lumilangexpand.js and the `.expanded.json` beside it;
 * `measure FILE` states what the parsed tree costs before and after. With
 * no arguments: two instances bind, patch and emit apart, and a nested one
 * reads `a.p.v`; what instances share holds no binding, and an instance made
 * to share another's binding is caught.
 */
#include <malloc.h>
#include <stdlib.h>

#include "lumilang_test_util.h"
#include "luminode.h"

static const char *DOC_TWO =
    "{\"lumilang\":1,\"id\":\"t\",\"components\":{"
      "\"strip\":{\"params\":{\"h\":20},\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\":\"box\",\"id\":\"bar\",\"width\":10,\"height\":{\"$\":\"lvl\"}},"
        "{\"type\":\"box\",\"id\":\"base\",\"width\":10,\"height\":{\"expr\":\"lvl / 2 + h\"}},"
        "{\"type\":\"button\",\"id\":\"hit\",\"text\":\"x\",\"on\":{\"tap\":\"hit\",\"hold\":\"/all\"}},"
        "{\"type\":\"pad\",\"id\":\"p\"}]}},"
      "\"pad\":{\"root\":{\"type\":\"box\",\"width\":10,\"height\":{\"$\":\"v\"}}}},"
    "\"root\":{\"type\":\"row\",\"children\":["
      "{\"type\":\"strip\",\"id\":\"a\"},{\"type\":\"strip\",\"id\":\"b\",\"h\":30}]}}";

#define STATE0 "{\"a.lvl\":40,\"b.lvl\":60,\"lvl\":99,\"a.p.v\":12,\"b.p.v\":14}"
#define STATE1 "{\"a.lvl\":10,\"b.lvl\":60,\"lvl\":99,\"a.p.v\":12,\"b.p.v\":14}"

static char got[160];

static void expect(const char *what, bool ok)
{
    start(what);
    if (ok) passed();
    else broke("%s", got);
}

/* Two widgets' heights, by id, into `got`; true when they are `a` and `b`. */
static bool heights(const char *ida, int32_t a, const char *idb, int32_t b)
{
    lv_obj_t *oa = by_id(lv_screen_active(), ida), *ob = by_id(lv_screen_active(), idb);
    int32_t ha = oa ? lv_obj_get_height(oa) : -1, hb = ob ? lv_obj_get_height(ob) : -1;
    snprintf(got, sizeof got, "%s is %d, %s is %d", ida, (int) ha, idb, (int) hb);
    return ha == a && hb == b;
}

static const char *tap_of(const char *id)
{
    const char *tap = NULL, *change = NULL;
    lv_obj_t *o = by_id(lv_screen_active(), id);
    if (o) lumilang_node_verbs(o, &tap, &change);
    return tap ? tap : "-";
}

static void two_instances_never_share_a_key_or_a_verb(void)
{
    lumilang_report_t rep;
    world();
    render(DOC_TWO, STATE0, &rep);
    expect("each instance reads its own key: a.lvl 40, b.lvl 60, never lvl", heights("a.bar", 40, "b.bar", 60));
    expect("an expr reads a.lvl and its instance's param: 40 / 2 + 20, 60 / 2 + 30", heights("a.base", 40, "b.base", 60));
    expect("a nested instance reads a.p.v and b.p.v, its root taking the id a.p", heights("a.p", 12, "b.p", 14));

    lv_obj_t *hit = by_id(lv_screen_active(), "a.hit");
    const char *hold = hit ? lumilang_node_hold_verb(hit) : NULL;
    snprintf(got, sizeof got, "taps %s / %s, hold %s", tap_of("a.hit"), tap_of("b.hit"), hold ? hold : "-");
    expect("each instance emits its own verb, and /all is the global one",
           !strcmp(tap_of("a.hit"), "a.hit") && !strcmp(tap_of("b.hit"), "b.hit") && hold && !strcmp(hold, "all"));
    snprintf(got, sizeof got, "an unscoped id is on the glass");
    expect("no unscoped id is left", !by_id(lv_screen_active(), "bar") && !by_id(lv_screen_active(), "p"));

    render_t r = render(DOC_TWO, STATE1, &rep);
    bool same = heights("a.bar", 10, "b.bar", 60);
    expect("a.lvl changing patches a alone, in place", same && !rebuilt(&r));
}

/* Keys the build keeps a node's handle for: no node two paths reach is one. */
static bool bound_key(int k)
{
    return k == LUMIK_TYPE || k == LUMIK__ || k == LUMIK_EXPR || k == LUMIK_EASE || k == LUMIK_ID || k == LUMIK_ON
        || k == LUMIK_BINDING || k == LUMIK_DRAG || k == LUMIK_SET || k == LUMIK_EMIT;
}

static bool reached_once(const luminode_doc_t *d, uint16_t h, uint8_t *seen)
{
    for (uint16_t k = luminode_first(d, h); k; k = luminode_next(d, k)) {
        if (seen[k] && bound_key(luminode_key(d, k))) {
            unsigned n = 0;
            const char *s = luminode_key_span(d, k, &n);
            snprintf(got, sizeof got, "`%.*s` (node %u) is reached twice", (int) n, s ? s : "", (unsigned) k);
            return false;
        }
        seen[k] = 1;
        if (!reached_once(d, k, seen)) return false;
    }
    return true;
}

/* No node, binding or trigger is reached by two paths; `got` names one that is. */
static bool bindings_unshared(const luminode_doc_t *d)
{
    uint8_t *seen = calloc(d->n, 1);
    snprintf(got, sizeof got, "none reached twice");
    bool ok = seen && reached_once(d, luminode_root(d), seen);
    free(seen);
    return ok;
}

/* The member `key` of the node whose id is `id`, 0 if there is none. */
static uint16_t member_of(const luminode_doc_t *d, uint16_t h, const char *id, int key)
{
    unsigned n = 0;
    uint16_t idh = luminode_get(d, h, LUMIK_ID);
    const char *s = idh ? luminode_span(d, idh, &n) : NULL;
    if (s && n == strlen(id) && !memcmp(s, id, n)) return luminode_get(d, h, key);
    for (uint16_t k = luminode_first(d, h), r; k; k = luminode_next(d, k))
        if ((r = member_of(d, k, id, key))) return r;
    return 0;
}

/* Sharing broken on purpose: b.bar's height made a.bar's. Both guards see it. */
static void an_instance_sharing_a_binding_is_caught(void)
{
    int err = 0;
    luminode_doc_t *d = luminode_parse(DOC_TWO, strlen(DOC_TWO), NULL);
    luminode_doc_t *wide = d ? lumilang_expand(d, &err) : NULL;
    luminode_free(d);
    uint16_t ha = wide ? member_of(wide, luminode_root(wide), "a.bar", LUMIK_HEIGHT) : 0;
    uint16_t hb = wide ? member_of(wide, luminode_root(wide), "b.bar", LUMIK_HEIGHT) : 0;
    if (!ha || !hb) {
        broke("a.bar or b.bar has no height in DOC_TWO written out");
        luminode_free(wide);
        return;
    }
    expect("as written out, no binding is reached twice", bindings_unshared(wide));
    luminode_nd(wide, hb)->payload = luminode_first(wide, ha);
    expect("b.bar sharing a.bar's `$`: reached twice, and caught", !bindings_unshared(wide));
    lumilang_report_t rep;
    world();
    lumilang_render_doc(wide, 0x5ea7u, strlen(DOC_TWO), STATE0, &rep);
    expect("...and drawn, b.bar reads a.lvl: the per-instance key check fails as it must",
           !heights("a.bar", 40, "b.bar", 60) && heights("a.bar", 40, "b.bar", 40));
}

/* Read a file as a stream arrives, the way the panel reads a document. */
static luminode_doc_t *parse_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    luminode_stream_t *s = f ? luminode_stream_new() : NULL;
    char piece[512];
    size_t n;
    while (s && (n = fread(piece, 1, sizeof piece, f)) > 0) luminode_stream_feed(s, piece, n);
    if (f) fclose(f);
    luminode_err_t err;
    return s ? luminode_stream_finish(s, &err) : NULL;
}

static FILE *s_out;
static bool to_out(void *ctx, const char *p, size_t n)
{
    (void) ctx;
    return fwrite(p, 1, n, s_out) == n;
}

/* `path` written out into `dir`, under its own file name; false if it could not be. */
static bool write_out(const char *path, const char *dir)
{
    char out[1040];
    const char *base = strrchr(path, '/');
    snprintf(out, sizeof out, "%s/%s", dir, base ? base + 1 : path);
    int err = 0;
    luminode_doc_t *d = parse_file(path);
    luminode_doc_t *wide = d ? lumilang_expand(d, &err) : NULL;
    s_out = fopen(out, "wb");
    bool ok = wide && s_out && luminode_write(wide, to_out, NULL);
    if (s_out) fclose(s_out);
    if (!ok) printf("  FAIL  %s: not written out (%d)\n", path, err);
    luminode_free(wide);
    luminode_free(d);
    return ok;
}

typedef struct { char *p; size_t n, cap; } text_t;

static bool to_text(void *ctx, const char *p, size_t n)
{
    text_t *t = ctx;
    if (t->n + n > t->cap) {
        char *more = realloc(t->p, t->cap = 2u * (t->n + n));
        if (!more) return false;
        t->p = more;
    }
    memcpy(t->p + t->n, p, n);
    t->n += n;
    return true;
}

/* `path` written out holds no binding twice; and, for components_share, the
 * same tree shared with nothing pinned does - so the guard can fail - while
 * still reading as the same document. */
static void shares_no_binding(const char *path)
{
    char what[256];
    int err = 0;
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    luminode_doc_t *d = parse_file(path), *wide = d ? lumilang_expand(d, &err) : NULL;
    text_t t = { 0 }, u = { 0 };
    luminode_doc_t *whole = wide && luminode_write(wide, to_text, &t) ? luminode_parse(t.p, t.n, NULL) : NULL;
    snprintf(what, sizeof what, "%.80s: written out, no binding is reached twice (%u nodes, %u unshared)",
             base, wide ? wide->n : 0u, whole ? whole->n : 0u);
    expect(what, whole && bindings_unshared(wide));
    if (whole && strstr(base, "components_share")) {
        static const uint32_t none[8];
        unsigned freed = luminode_share(whole, none);
        bool same = luminode_write(whole, to_text, &u) && u.n == t.n && !memcmp(u.p, t.p, t.n);
        snprintf(what, sizeof what, "%.80s, nothing pinned: %u nodes freed, reads the same, a binding reached twice",
                 base, freed);
        expect(what, same && !bindings_unshared(whole));
    }
    free(t.p);
    free(u.p);
    luminode_free(whole);
    luminode_free(wide);
    luminode_free(d);
}

/* On the target: 8 B a node and 256 B a pool chunk, a 4 B pointer to each
 * chunk, 6 B an unknown name, and the header. */
static size_t target_bytes(const luminode_doc_t *d)
{
    return (size_t) d->node_chunks * LUMINODE_NODE_CHUNK * sizeof(luminode_t)
         + (size_t) d->pool_chunks * LUMINODE_POOL_CHUNK
         + (size_t) (d->node_chunks + d->pool_chunks) * 4u
         + (size_t) d->n_unknown * sizeof(luminode_unknown_t) + 20u;
}

static size_t s_base, s_peak;
static size_t heap_now(void) { return mallinfo2().uordblks - s_base; }
/* luminode asks before each chunk it takes: the high-water mark, sampled there. */
static size_t heap_asked(void)
{
    if (heap_now() > s_peak) s_peak = heap_now();
    return SIZE_MAX / 2;
}

static void measure(const char *path)
{
    s_base = mallinfo2().uordblks;
    s_peak = 0;
    luminode_heap_free = heap_asked;
    luminode_doc_t *d = parse_file(path);
    size_t src = heap_now();
    int err = 0;
    luminode_doc_t *wide = d ? lumilang_expand(d, &err) : NULL;
    size_t both = heap_now();
    if (!wide) return;
    printf("%s: source %u values, %u pool B = %zu B on target, %zu B host heap; "
           "written out %u values, %u pool B = %zu B on target, %zu B host heap; peak %zu B host heap\n",
           path, d->n, d->text_len, target_bytes(d), src,
           wide->n, wide->text_len, target_bytes(wide), both - src, s_peak > both ? s_peak : both);
    luminode_free(wide);
    luminode_free(d);
}

/* LUMILANG_FIXTURES (`:`-separated) written out into LUMILANG_OUT, and measured
 * when LUMILANG_MEASURE is set: test_lumilang_expand.py's side of the check. */
static void fixtures(void)
{
    const char *list = getenv("LUMILANG_FIXTURES"), *dir = getenv("LUMILANG_OUT"), *m = getenv("LUMILANG_MEASURE");
    char path[512];
    for (const char *p = list; p && *p && dir;) {
        size_t n = strcspn(p, ":");
        snprintf(path, sizeof path, "%.*s", (int) n, p);
        if (!write_out(path, dir)) fails++;
        shares_no_binding(path);
        if (m && *m) measure(path);
        p += n + (p[n] == ':');
    }
}

int main(void)
{
    two_instances_never_share_a_key_or_a_verb();
    an_instance_sharing_a_binding_is_caught();
    fixtures();
    printf("%d check(s), %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
