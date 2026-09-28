/*
 * UI-58 - a component rendered from its definition, through each instance's
 * scope, is the document written out.
 *
 *     python3 panel/test/test_lumilang_templates.py
 *
 * Built with LUMILANG_TEMPLATES and LUMILANG_READ_TRACE. LUMILANG_CASES names
 * `template|written-out|state0|state1` per line: each document is rendered at
 * state0 and patched to state1, and the two must agree on the widgets built,
 * the bound properties recorded, every state key read, and whether the patch
 * rebuilt.
 */
#include <stdlib.h>

#pragma GCC diagnostic ignored "-Wunused-function"   /* the util's by_id: nothing here is found by id */
#include "lumilang_test_util.h"

/* lumilang_internal.h's, which a test cannot include. */
int lumilang_fast_debug(int *eases);

#define READS 8192

static char s_reads[READS];
static size_t s_n_reads;
static bool s_reads_cut;

void lumilang_read_trace(const char *pre, unsigned plen, const char *name, unsigned len)
{
    if (s_n_reads + plen + len + 2 > READS) { s_reads_cut = true; return; }
    memcpy(s_reads + s_n_reads, pre, plen);
    memcpy(s_reads + s_n_reads + plen, name, len);
    s_n_reads += plen + len;
    s_reads[s_n_reads++] = '\n';
    s_reads[s_n_reads] = '\0';
}

typedef struct {
    int nodes, fp, eases, patch_created;
    bool rebuilt;
    char reads0[READS], reads1[READS];
} run_t;

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = len >= 0 ? malloc((size_t) len + 1) : NULL;
    size_t n = s ? fread(s, 1, (size_t) len, f) : 0;
    if (s) s[n] = '\0';
    fclose(f);
    return s;
}

static void trace_reset(void)
{
    s_n_reads = 0;
    s_reads[0] = '\0';
}

/* `doc` rendered at `s0`, then given `s1`. */
static void run_doc(const char *doc, const char *s0, const char *s1, run_t *out)
{
    lumilang_report_t rep;
    world();
    trace_reset();
    render(doc, s0, &rep);
    out->nodes = rep.nodes;
    out->fp = lumilang_fast_debug(&out->eases);
    memcpy(out->reads0, s_reads, s_n_reads + 1);
    trace_reset();
    render_t r = render(doc, s1, &rep);
    out->rebuilt = rebuilt(&r);
    out->patch_created = r.created;
    memcpy(out->reads1, s_reads, s_n_reads + 1);
}

static char got[256];

static void expect(const char *what, bool ok)
{
    start(what);
    if (ok) passed();
    else broke("%s", got);
}

/* The first line two read traces disagree on, into `got`. */
static bool same_reads(const char *a, const char *b)
{
    size_t i = 0;
    while (a[i] && a[i] == b[i]) i++;
    if (!a[i] && !b[i]) return true;
    while (i && a[i - 1] != '\n') i--;
    snprintf(got, sizeof got, "template reads \"%.40s\", written out \"%.40s\"", a + i, b + i);
    return false;
}

static run_t s_tpl, s_wide;

static void compare(const char *name, char *tpl, char *wide, char *s0, char *s1)
{
    char what[160];
    run_doc(tpl, s0, s1, &s_tpl);
    run_doc(wide, s0, s1, &s_wide);
    snprintf(got, sizeof got, "template %d widgets, %d entries, %d ease slots; written out %d, %d, %d",
             s_tpl.nodes, s_tpl.fp, s_tpl.eases, s_wide.nodes, s_wide.fp, s_wide.eases);
    snprintf(what, sizeof what, "%s: the same widgets, bound properties and ease slots recorded", name);
    expect(what, s_tpl.nodes == s_wide.nodes && s_tpl.fp == s_wide.fp && s_tpl.eases == s_wide.eases
                 && s_tpl.nodes > 0);
    snprintf(what, sizeof what, "%s: the same state keys read, in order, building", name);
    expect(what, same_reads(s_tpl.reads0, s_wide.reads0) && !s_reads_cut && s_tpl.reads0[0]);
    snprintf(what, sizeof what, "%s: the same state keys read, patching", name);
    expect(what, same_reads(s_tpl.reads1, s_wide.reads1) && !s_reads_cut);
    snprintf(got, sizeof got, "template %s (%d built), written out %s (%d built)",
             s_tpl.rebuilt ? "rebuilt" : "patched", s_tpl.patch_created,
             s_wide.rebuilt ? "rebuilt" : "patched", s_wide.patch_created);
    snprintf(what, sizeof what, "%s: the state change patches as the written-out document does", name);
    expect(what, s_tpl.rebuilt == s_wide.rebuilt && s_tpl.patch_created == s_wide.patch_created && !s_wide.rebuilt);
}

/* One LUMILANG_CASES line, `template|written-out|state0|state1`. */
static void run_case(char *ln)
{
    char *f[4] = { ln, NULL, NULL, NULL };
    for (int k = 1; k < 4 && f[k - 1]; k++) {
        f[k] = strchr(f[k - 1], '|');
        if (f[k]) *f[k]++ = '\0';
    }
    char *tpl = slurp(f[0]), *wide = f[1] ? slurp(f[1]) : NULL;
    char *s0 = f[2] ? slurp(f[2]) : NULL, *s1 = f[3] ? slurp(f[3]) : NULL;
    const char *base = strrchr(f[0], '/');
    if (tpl && wide && s0 && s1) compare(base ? base + 1 : f[0], tpl, wide, s0, s1);
    else { printf("  FAIL  %s: a case file is missing\n", f[0]); fails++; }
    free(tpl);
    free(wide);
    free(s0);
    free(s1);
}

int main(void)
{
    char *cases = slurp(getenv("LUMILANG_CASES") ? getenv("LUMILANG_CASES") : "");
    for (char *ln = cases ? strtok(cases, "\n") : NULL; ln; ln = strtok(NULL, "\n")) run_case(ln);
    free(cases);
    printf("%d check(s), %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
