/*
 * UI-58 - a component written out once per instance, scoped by its id.
 *
 *     python3 panel/test/test_lumilang_expand.py
 *
 * `expand FILE...` prints each document written out, for the Python side to
 * hold against @lumilang/check's lumilangexpand.js and the `.expanded.json` beside it;
 * `measure FILE` states what the parsed tree costs before and after. With
 * no arguments: two instances bind, patch and emit apart, and a nested one
 * reads `a.p.v`.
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
        if (m && *m) measure(path);
        p += n + (p[n] == ':');
    }
}

int main(void)
{
    two_instances_never_share_a_key_or_a_verb();
    fixtures();
    printf("%d check(s), %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
