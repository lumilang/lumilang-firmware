/*
 * UI-58 - a component instance's scope: its prefix, copy and caller.
 *
 *     python3 panel/test/test_lumilang_scope.py
 *
 * With no arguments: the scopes of two instances, a nested one and a repeat
 * of instances, the names they resolve, and the refusals lumilang_expand()
 * gives. LUMILANG_FIXTURES (`:`-separated) have their scopes written into
 * LUMILANG_OUT, for test_lumilang_scope.py to hold against lumilangexpand.js.
 */
#include <stdlib.h>

#pragma GCC diagnostic ignored "-Wunused-function"   /* the util's render helpers: no widget is built here */
#include "lumilang_test_util.h"
#include "luminode.h"

/* lumilang_internal.h's, which a test cannot include. */
int lumilang_scope_debug(const luminode_doc_t *d, const luminode_doc_t *state, unsigned at,
                      const char *name, char *out, size_t cap);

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

static char got[512];

static luminode_doc_t *parse(const char *s)
{
    return luminode_parse(s, strlen(s), NULL);
}

static void expect(const char *what, bool ok)
{
    start(what);
    if (ok) passed();
    else broke("%s", got);
}

/* What `name` reads in scope `at` of `doc`, into `got`. */
static const char *reads(const char *doc, unsigned at, const char *name)
{
    luminode_doc_t *d = parse(doc), *st = parse(STATE);
    if (lumilang_scope_debug(d, st, at, name, got, sizeof got) < 0) snprintf(got, sizeof got, "refused");
    luminode_free(d);
    luminode_free(st);
    return got;
}

static void scopes_of_two_instances_a_nested_one_and_a_repeat(void)
{
    luminode_doc_t *d = parse(DOC_TWO);
    lumilang_scope_debug(d, NULL, 0, NULL, got, sizeof got);
    luminode_free(d);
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

static void refusals_match_the_expander(void)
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
    luminode_doc_t *d = parse(doc);
    int err = 0, got_err = lumilang_scope_debug(d, NULL, 0, NULL, got, sizeof got);
    luminode_doc_t *wide = lumilang_expand(d, &err);
    snprintf(got, sizeof got, "scopes %d, expander %d", got_err, err);
    expect("a prefix past 96 is refused as the expander refuses it", err && got_err == -err);
    luminode_free(wide);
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
        luminode_free(d);
        free(text);
        p += n + (p[n] == ':');
    }
}

int main(void)
{
    scopes_of_two_instances_a_nested_one_and_a_repeat();
    a_name_resolves_by_its_scope();
    refusals_match_the_expander();
    fixtures();
    printf("%d check(s), %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
