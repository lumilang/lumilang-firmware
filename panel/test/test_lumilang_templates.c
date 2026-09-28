/*
 * UI-58 - a component rendered from its definition, through each instance's
 * scope, is the document written out.
 *
 *     python3 panel/test/test_lumilang_templates.py
 *
 * Built with LUMILANG_TEMPLATES and LUMILANG_READ_TRACE. LUMILANG_CASES names
 * `template|written-out|state0|state1` per line: each document is rendered at
 * state0 and patched to state1, and the two must agree on the widgets built,
 * the bound properties recorded, every state key read, whether the patch
 * rebuilt, every widget's id and verbs, what each drag writes and reports,
 * what every tap emits, and the node ceiling that refuses them.
 */
#include <stdarg.h>
#include <stdlib.h>

#pragma GCC diagnostic ignored "-Wunused-function"   /* the util's render helpers this test does not call */
#include "lumilang_test_util.h"

/* lumilang_internal.h's, which a test cannot include. */
int lumilang_fast_debug(int *eases);
int lumilang_drag_debug(lv_obj_t *o, char *out, size_t cap);

#define READS (1 << 17)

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
    esp_err_t err;   /* the first render's: a refusal ends the run */
    bool rebuilt;
    char reads0[READS], reads1[READS], tree[READS], taps[READS];
} run_t;

/* Appended to `buf`, which holds READS bytes. */
static void add(char *buf, const char *fmt, ...)
{
    size_t at = strlen(buf);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + at, READS - at, fmt, ap);
    va_end(ap);
}

/* Every widget under `o` in order: its id, its tap, change and hold verbs, and what a drag on it writes. */
static void tree(lv_obj_t *o, char *buf)
{
    const char *tap = NULL, *chg = NULL, *hold = lumilang_node_hold_verb(o), *id = lv_obj_get_user_data(o);
    char drag[96] = "-";
    lumilang_node_verbs(o, &tap, &chg);
    lumilang_drag_debug(o, drag, sizeof drag);
    add(buf, "%s|%s|%s|%s|%s\n", id ? id : "-", tap ? tap : "-", chg ? chg : "-", hold ? hold : "-", drag);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) tree(lv_obj_get_child(o, i), buf);
}

static char *s_taps;
static void on_emit(const char *verb, const char *from) { add(s_taps, "emit %s from %s\n", verb, from ? from : "-"); }
static void on_value(const char *verb, const char *from, double v) { add(s_taps, "value %s %s %g\n", verb, from, v); }

/* The ids under `o`, in order, copied: a tap can rebuild the tree. */
#define TAPS 64
static int ids_under(lv_obj_t *o, char (*ids)[48], int n)
{
    const char *id = lv_obj_get_user_data(o);
    if (id && n < TAPS) snprintf(ids[n++], sizeof ids[0], "%s", id);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) n = ids_under(lv_obj_get_child(o, i), ids, n);
    return n;
}

/* Every widget with an id tapped, in order, found afresh each time, with what it emitted. */
static void tap_all(char *buf)
{
    static char ids[TAPS][48];
    int n = ids_under(lv_layer_top(), ids, ids_under(lv_screen_active(), ids, 0));
    s_taps = buf;
    for (int i = 0; i < n; i++) {
        lv_obj_t *o = by_id(lv_screen_active(), ids[i]);
        if (!o) o = by_id(lv_layer_top(), ids[i]);
        add(buf, "tap %s%s\n", ids[i], o ? "" : " (gone)");
        lvmock_defer_async(true);
        lvmock_fire(o, LV_EVENT_CLICKED);
        lvmock_defer_async(false);
        lvmock_run_async();
    }
}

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
    out->err = lumilang_render(doc, s0, &rep);
    if (out->err != ESP_OK) return;
    out->nodes = rep.nodes;
    out->fp = lumilang_fast_debug(&out->eases);
    memcpy(out->reads0, s_reads, s_n_reads + 1);
    out->tree[0] = out->taps[0] = '\0';
    tree(lv_screen_active(), out->tree);
    tree(lv_layer_top(), out->tree);
    trace_reset();
    render_t r = render(doc, s1, &rep);
    out->rebuilt = rebuilt(&r);
    out->patch_created = r.created;
    memcpy(out->reads1, s_reads, s_n_reads + 1);
    lumilang_set_emit_cb(on_emit);
    lumilang_set_value_cb(on_value);
    tap_all(out->taps);
    lumilang_set_emit_cb(NULL);
    lumilang_set_value_cb(NULL);
}

/* The smallest node ceiling `doc` renders under, as lumilang_set_max_nodes() sets it; -1 past 2048. */
static int ceiling(const char *doc, const char *st)
{
    lumilang_report_t rep;
    int lo = 1, hi = 2048;
    world();
    lumilang_set_max_nodes(hi);
    if (lumilang_render(doc, st, &rep) != ESP_OK) return -1;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        world();
        lumilang_set_max_nodes(mid);
        if (lumilang_render(doc, st, &rep) == ESP_OK) hi = mid;
        else lo = mid + 1;
    }
    lumilang_set_max_nodes(0);
    return lo;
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
    if (s_tpl.err != ESP_OK || s_wide.err != ESP_OK) {
        snprintf(got, sizeof got, "template %s, written out %s", esp_err_to_name(s_tpl.err), esp_err_to_name(s_wide.err));
        snprintf(what, sizeof what, "%s: refused alike", name);
        expect(what, s_tpl.err == s_wide.err);
        return;
    }
    snprintf(got, sizeof got, "template %d widgets, %d entries, %d ease slots; written out %d, %d, %d",
             s_tpl.nodes, s_tpl.fp, s_tpl.eases, s_wide.nodes, s_wide.fp, s_wide.eases);
    snprintf(what, sizeof what, "%s: the same widgets, bound properties and ease slots recorded", name);
    expect(what, s_tpl.nodes == s_wide.nodes && s_tpl.fp == s_wide.fp && s_tpl.eases == s_wide.eases
                 && s_tpl.nodes > 0);
    if (s_reads_cut) snprintf(got, sizeof got, "the read trace overflowed READS");
    snprintf(what, sizeof what, "%s: the same state keys read, in order, building", name);
    expect(what, same_reads(s_tpl.reads0, s_wide.reads0) && !s_reads_cut);
    snprintf(what, sizeof what, "%s: the same state keys read, patching", name);
    expect(what, same_reads(s_tpl.reads1, s_wide.reads1) && !s_reads_cut);
    snprintf(got, sizeof got, "template %s (%d built), written out %s (%d built)",
             s_tpl.rebuilt ? "rebuilt" : "patched", s_tpl.patch_created,
             s_wide.rebuilt ? "rebuilt" : "patched", s_wide.patch_created);
    snprintf(what, sizeof what, "%s: the state change patches as the written-out document does", name);
    expect(what, s_tpl.rebuilt == s_wide.rebuilt && s_tpl.patch_created == s_wide.patch_created);
    snprintf(what, sizeof what, "%s: every widget's id and verbs, and what a drag writes and reports", name);
    expect(what, same_reads(s_tpl.tree, s_wide.tree));
    snprintf(what, sizeof what, "%s: every tap emits and writes what the written-out one does", name);
    expect(what, same_reads(s_tpl.taps, s_wide.taps));
    int ct = ceiling(tpl, s0), cw = ceiling(wide, s0);
    snprintf(got, sizeof got, "template needs a ceiling of %d nodes, written out %d", ct, cw);
    snprintf(what, sizeof what, "%s: refused under the same node ceiling", name);
    expect(what, ct == cw && cw > 0);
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
    int was = fails;
    if (tpl && wide && s0 && s1) compare(base ? base + 1 : f[0], tpl, wide, s0, s1);
    else { printf("  FAIL  %s: a case file is missing\n", f[0]); fails++; }
    FILE *failed = fails != was && getenv("LUMILANG_FAILED") ? fopen(getenv("LUMILANG_FAILED"), "a") : NULL;
    if (failed) {   /* fuzz_templates.py --record keeps the document */
        fprintf(failed, "%s\n", f[0]);
        fclose(failed);
    }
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
