/*
 * UI-58 - a component instance's scope: its prefix, copy and caller.
 *
 *     python3 panel/test/test_lumilang_scope.py
 *
 * With no arguments: the scopes of two instances, a nested one and a repeat
 * of instances, the names they resolve, and the refusals. LUMILANG_FIXTURES
 * (`:`-separated) have their scopes written into LUMILANG_OUT, for
 * test_lumilang_scope.py to hold against lumilangexpand.js.
 */
#include <stdlib.h>

#pragma GCC diagnostic ignored "-Wunused-function"   /* the util's render helpers: no widget is built here */
#include "lumilang_test_util.h"
#include "luminode.h"

/* lumilang_internal.h's, which a test cannot include. */
int lumilang_scope_debug(const luminode_doc_t *d, const luminode_doc_t *state, unsigned at,
                      const char *name, char *out, size_t cap);
int lumilang_scope_depth(const luminode_doc_t *d);
int lumilang_doc_depth(const luminode_doc_t *d);

static const char *DOC_TWO =
    "{\"lumilang\":1,\"id\":\"t\",\"components\":{"
      "\"strip\":{\"params\":{\"h\":20},\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\":\"box\",\"id\":\"bar\",\"height\":{\"$\":\"lvl\"}},"
        "{\"type\":\"pad\",\"id\":\"p\"}]}},"
      "\"pad\":{\"root\":{\"type\":\"box\",\"height\":{\"$\":\"v\"}}}},"
    "\"root\":{\"type\":\"row\",\"children\":["
      "{\"type\":\"strip\",\"id\":\"a\"},"
      "{\"type\":\"repeat\",\"count\":2,\"children\":[{\"type\":\"strip\",\"id\":\"r\"}]}]}}";

static const char *STATE = "{\"a.lvl\":40,\"lvl\":99,\"a.p.v\":12,\"r_1.p.v\":7,\".it\":5,\"a..it\":6}";

static char got[512], got_text[96];

static luminode_doc_t *parse(const char *s)
{
    return luminode_parse(s, strlen(s), NULL);
}

/* lumilang_scope_debug over the text `doc`, with STATE when `name` is asked: its length or refusal, its text in `out`. */
static int debug(const char *doc, unsigned at, const char *name, char *out, size_t cap)
{
    luminode_doc_t *d = parse(doc), *st = name ? parse(STATE) : NULL;
    int w = lumilang_scope_debug(d, st, at, name, out, cap);
    luminode_free(st);
    luminode_free(d);
    return w;
}

/* What `name` reads in scope `at` of `doc`, into `got`. */
static const char *reads(const char *doc, unsigned at, const char *name)
{
    int w = debug(doc, at, name, got, sizeof got);
    if (w < 0) snprintf(got, sizeof got, "refused");
    return got;
}

/* The scopes of `doc`, into `out`. */
static int scopes_of(const char *doc, char *out, size_t room)
{
    return debug(doc, 0, NULL, out, room);
}

static void scopes_of_two_instances_a_nested_one_and_a_repeat(void)
{
    scopes_of(DOC_TWO, got, sizeof got);
    expect("a, a.p, then a copy per i and r_<i>, r_<i>.p inside it",
           !strcmp(got, "I 0 -1 0 1 a.\nI 1 -1 0 2 a.p.\n"
                        "C 0 0 2 0 \nI 3 -1 0 1 r_0.\nI 4 -1 0 2 r_0.p.\n"
                        "C 0 1 2 0 \nI 6 -1 0 1 r_1.\nI 7 -1 0 2 r_1.p.\n"));
}

static void a_name_resolves_by_its_scope(void)
{
    expect("lvl in a reads a.lvl", !strcmp(reads(DOC_TWO, 1, "lvl"), "40"));
    expect("v in a.p reads a.p.v", !strcmp(reads(DOC_TWO, 2, "v"), "12"));
    expect("v in r_1.p reads r_1.p.v, compared in two parts", !strcmp(reads(DOC_TWO, 8, "v"), "7"));
    expect("/lvl in a is the document's lvl", !strcmp(reads(DOC_TWO, 1, "/lvl"), "99"));
    expect(".it in a is the key as written, never a..it", !strcmp(reads(DOC_TWO, 1, ".it"), "5"));
    expect("lvl at the document is lvl", !strcmp(reads(DOC_TWO, 0, "lvl"), "99"));
    expect("v in a copy has the copy's (empty) prefix: absent", !strcmp(reads(DOC_TWO, 3, "v"), "-"));
    expect("a document with no components reads /lvl as written: absent",
           !strcmp(reads("{\"lumilang\":1,\"id\":\"t\",\"root\":{\"type\":\"box\"}}", 0, "/lvl"), "-"));
}

static void a_prefix_past_96_is_refused(void)
{
    char doc[1024], id[40];
    memset(id, 'x', sizeof id - 1);
    id[sizeof id - 1] = '\0';
    snprintf(doc, sizeof doc,
             "{\"lumilang\":1,\"id\":\"t\",\"components\":{"
               "\"c\":{\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"d\",\"id\":\"%s\"}]}},"
               "\"d\":{\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"e\",\"id\":\"%s\"}]}},"
               "\"e\":{\"root\":{\"type\":\"box\"}}},"
             "\"root\":{\"type\":\"c\",\"id\":\"%s\"}}", id, id, id);
    int err = scopes_of(doc, got, sizeof got);
    snprintf(got, sizeof got, "scopes gave %d", err);
    expect("a prefix past 96 is refused as too big", err == -LUMINODE_E_TOO_BIG);
}

/* `depth` components, each holding an instance of the next, and one instance of the first. */
static void nested(char *doc, size_t cap, int depth)
{
    size_t n = (size_t) snprintf(doc, cap, "{\"lumilang\":1,\"id\":\"t\",\"components\":{");
    for (int i = 1; i <= depth; i++) {
        const char *sep = i > 1 ? "," : "";
        if (i < depth)
            n += (size_t) snprintf(doc + n, cap - n, "%s\"c%d\":{\"root\":{\"type\":\"col\",\"children\":"
                                   "[{\"type\":\"c%d\",\"id\":\"n\"}]}}", sep, i, i + 1);
        else
            n += (size_t) snprintf(doc + n, cap - n, "%s\"c%d\":{\"root\":{\"type\":\"box\"}}", sep, i);
    }
    (void) snprintf(doc + n, cap - n, "},\"root\":{\"type\":\"c1\",\"id\":\"i\"}}");
}

static int instances_of(int depth)
{
    char doc[2048], dump[4096];
    nested(doc, sizeof doc, depth);
    int w = scopes_of(doc, dump, sizeof dump), n = 0;
    for (int i = 0; i < w; i++) n += dump[i] == '\n';
    snprintf(got, sizeof got, "%d instances of %d nested", n, depth);
    return w < 0 ? -1 : n;
}

static void nesting_stops_at_eight(void)
{
    expect("8 nested components are 8 instances", instances_of(8) == 8);
    expect("a 9th nests no further: it is the unknown type it is drawn as", instances_of(9) == 8);
}

/* `n` boxes around `inner`, appended at `at`. */
static int boxes(char *out, size_t cap, int at, int n, const char *inner)
{
    for (int k = 0; k < n; k++) at += snprintf(out + at, cap - (size_t) at, "{\"type\":\"box\",\"children\":[");
    at += snprintf(out + at, cap - (size_t) at, "%s", inner);
    for (int k = 0; k < n; k++) at += snprintf(out + at, cap - (size_t) at, "]}");
    return at;
}

/* Two nested instances, `b0` and `b1` boxes deep, the inner around `leaf`; `flat` is the same written out. */
static void two_deep(char *doc, char *flat, size_t cap, int b0, int b1, const char *leaf)
{
    int at = snprintf(doc, cap, "{\"lumilang\":1,\"id\":\"t\",\"components\":{\"c0\":{\"root\":");
    at = boxes(doc, cap, at, b0, "{\"type\":\"c1\",\"id\":\"j\"}");
    at += snprintf(doc + at, cap - (size_t) at, "},\"c1\":{\"root\":");
    at = boxes(doc, cap, at, b1, leaf);
    snprintf(doc + at, cap - (size_t) at, "}},\"root\":{\"type\":\"c0\",\"id\":\"i\"}}");
    static char inner[2048];
    boxes(inner, sizeof inner, 0, b1, leaf);
    at = snprintf(flat, cap, "{\"lumilang\":1,\"id\":\"t\",\"root\":");
    at = boxes(flat, cap, at, b0, inner);
    snprintf(flat + at, cap - (size_t) at, "}");
}

/* lumilangcheck's jsonDepth(): containers open at the deepest point, plus the value there. */
static int json_depth(const char *s)
{
    int d = 0, most = 0;
    for (bool str = false; *s; s++) {
        if (str) { if (*s == '\\') s++; else if (*s == '"') str = false; continue; }
        if (*s == '"') str = true;
        else if (*s == '{' || *s == '[') { if (++d > most) most = d; }
        else if (*s == '}' || *s == ']') d--;
    }
    return most + 1;
}

/* DEV-21: the scopes walk refuses a document whose written-out JSON nests past LUMINODE_MAX_DEPTH before
 * it recurses deeper, at the depth lumilangcheck counts it; each half here parses on its own. */
static void the_written_out_document_nests_at_most_32(void)
{
    static char doc[8192], flat[8192];
    bool at32 = false, past = false;
    for (int b1 = 1; b1 <= 9; b1++)
        for (int leaf = 0; leaf < 3; leaf++) {   /* plain; a style one level in; a `set` of strings, two */
            static const char *const LEAF[] = { "{\"type\":\"box\"}", "{\"type\":\"box\",\"style\":{\"pad\":1}}",
                                                "{\"type\":\"box\",\"on\":{\"tap\":{\"set\":{\"m\":\"x\"}}}}" };
            two_deep(doc, flat, sizeof doc, 6, b1, LEAF[leaf]);
            luminode_doc_t *d = parse(doc);
            if (!d) continue;
            int want = json_depth(flat), have = lumilang_scope_depth(d);
            luminode_free(d);
            at32 |= want == LUMINODE_MAX_DEPTH && have == want;
            past |= want == LUMINODE_MAX_DEPTH + 1 && have == -LUMINODE_E_TOO_DEEP;
            snprintf(got_text, sizeof got_text, "written out %d deep: %d", want, have);
            expect(got_text, want <= LUMINODE_MAX_DEPTH ? have == want : have == -LUMINODE_E_TOO_DEEP);
        }
    expect("one written out exactly LUMINODE_MAX_DEPTH deep is walked", at32);
    expect("and one a level deeper is refused", past);
    /* The document that overflowed the LVGL task on QEMU: four nested instances of six boxes, 53 deep written out. */
    static char nest[8192];
    int at = snprintf(nest, sizeof nest, "{\"lumilang\":1,\"id\":\"t\",\"components\":{");
    for (int i = 0; i < 4; i++) {
        char inner[48];
        snprintf(inner, sizeof inner, i < 3 ? "{\"type\":\"c%d\",\"id\":\"i%d\"}" : "{\"type\":\"polygon\"}", i + 1, i + 1);
        at += snprintf(nest + at, sizeof nest - (size_t) at, "%s\"c%d\":{\"root\":", i ? "," : "", i);
        at = boxes(nest, sizeof nest, at, 6, inner);
        at += snprintf(nest + at, sizeof nest - (size_t) at, "}");
    }
    snprintf(nest + at, sizeof nest - (size_t) at, "},\"root\":{\"type\":\"box\",\"children\":[{\"type\":\"c0\",\"id\":\"i0\"}]}}");
    luminode_doc_t *d = parse(nest);
    expect("the 4 x 6 nested-component document parses", d != NULL);
    expect("and its scopes are refused, too deep, before the walk overflows", d && lumilang_scope_depth(d) == -LUMINODE_E_TOO_DEEP);
    luminode_free(d);
}

/* A file read whole, or NULL. */
static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = len >= 0 ? malloc((size_t) len + 1) : NULL;
    *n = s ? fread(s, 1, (size_t) len, f) : 0;
    fclose(f);
    return s;
}

static void fixtures(void)
{
    const char *list = getenv("LUMILANG_FIXTURES"), *dir = getenv("LUMILANG_OUT");
    static char dump[1 << 16];
    char path[512], out[1040];
    unsigned nth = 0;
    for (const char *p = list; p && *p && dir;) {
        size_t n = strcspn(p, ":"), len = 0;
        snprintf(path, sizeof path, "%.*s", (int) n, p);
        char *text = slurp(path, &len);
        luminode_err_t err = LUMINODE_OK;
        luminode_doc_t *d = text ? luminode_parse(text, len, &err) : NULL;
        int w = d ? lumilang_scope_debug(d, NULL, 0, NULL, dump, sizeof dump) : -1;
        const char *base = strrchr(path, '/');
        snprintf(out, sizeof out, "%s/%s.scopes", dir, base ? base + 1 : path);
        FILE *f = w >= 0 ? fopen(out, "wb") : NULL;
        if (f) { fwrite(dump, 1, (size_t) w, f); fclose(f); }
        else { printf("  FAIL  %s: no scopes (%d)\n", path, w); fails++; }
        snprintf(out, sizeof out, "%s/%u.depth", dir, nth++);   /* by position: two documents can share a name @req DEV-21 */
        if ((f = fopen(out, "wb"))) {   /* -1 -1: it did not parse, which the comparison reports */
            if (d) fprintf(f, "%d %d\n", lumilang_scope_depth(d), lumilang_doc_depth(d));
            else fprintf(f, "-1 -1\n");
            fclose(f);
        }
        luminode_free(d);
        free(text);
        p += n + (p[n] == ':');
    }
}

RUN_ALL(scopes_of_two_instances_a_nested_one_and_a_repeat, a_name_resolves_by_its_scope, a_prefix_past_96_is_refused,
        nesting_stops_at_eight, the_written_out_document_nests_at_most_32, fixtures)
