/*
 * UI-58 - a component rendered from its definition, through each instance's scope, is the document written out, on the
 * records build (python3 panel/test/test_lumilang_templates.py). Built with LUMILANG_READ_TRACE. LUMILANG_CASES names
 * `template|written-out|state0|state1` per line: each is rendered at state0 and patched to state1, and the two agree on
 * the records built, ease slots, state keys read, patch or rebuild, every record's id and verbs, what taps and drags
 * emit and leave shown, and the node ceiling.
 */
#include <stdarg.h>
#include <stdlib.h>

#include "lumilang_records_rig.h"

/* lumilang_internal.h's, which a test cannot include. */
int lumilang_fast_debug(int *eases);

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
    int nodes, fast, eases, patch_rows;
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

#define FIELD(text) ((text) ? (text) : "-")

/* Every row `pane` shows, in the dump's order: its id, its tap, change and hold verbs, whether a drag is its finger's
 * and whether it shows; the rows' count. */
static int tree(void *pane, char *buffer)
{
    lumilang_dump_record_t row;
    int index = 0;
    for (; lumilang_dump_row(pane, index, &row); index++)
        add(buffer, "%s|%s|%s|%s|%d|%d\n", FIELD(row.id), FIELD(row.tap), FIELD(row.change), FIELD(row.hold), row.drag,
            row.hidden);
    return index;
}

static char *s_taps;
static void on_emit(const char *verb, const char *from) { add(s_taps, "emit %s from %s\n", verb, FIELD(from)); }
static void on_value(const char *verb, const char *from, double value) { add(s_taps, "value %s %s %g\n", verb, FIELD(from), value); }

/* The ids of the shown rows of `pane`, in order, copied (a tap can rebuild the tree), each marked when a drag is its
 * finger's. */
#define TAPS 64
static int ids_in(void *pane, char (*ids)[48], bool *drags, int count)
{
    lumilang_dump_record_t row;
    for (int index = 0; count < TAPS && lumilang_dump_row(pane, index, &row); index++)
        if (row.id && !row.hidden) {
            drags[count] = row.drag;
            snprintf(ids[count++], sizeof ids[0], "%s", row.id);
        }
    return count;
}

/* Every shown record with an id tapped at its middle, in order, found afresh each time, and each drag's record
 * dragged 20 px right and down, with what each emitted; then the rows they leave. */
static void tap_all(char *buffer)
{
    static char ids[TAPS][48];
    static bool drags[TAPS];
    int count = ids_in(rig_overlay(), ids, drags, ids_in((void *) rig_screen(), ids, drags, 0));
    s_taps = buffer;
    for (int at = 0; at < count; at++) {
        lumilang_dump_record_t row;
        bool found = rig_record(ids[at], &row);
        add(buffer, "%s %s%s\n", drags[at] ? "drag" : "tap", ids[at], found ? "" : " (gone)");
        if (!found) continue;
        int32_t x = (row.area.x1 + row.area.x2) / 2, y = (row.area.y1 + row.area.y2) / 2;
        if (!drags[at]) {
            rig_tap(x, y);
            continue;
        }
        rig_finger(x, y, true, rig_now() + 20);
        for (int step = 1; step <= 4; step++) rig_finger(x + 5 * step, y + 5 * step, true, rig_now() + 20);
        rig_finger(x + 20, y + 20, false, rig_now() + 20);
        rig_run(rig_now() + 5);
    }
    tree((void *) rig_screen(), buffer);
    tree(rig_overlay(), buffer);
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
    out->err = lumilang_load(doc, s0, &rep);
    if (out->err != ESP_OK) return;
    rig_run(rig_now() + 5);
    out->nodes = rep.nodes;
    out->fast = lumilang_fast_debug(&out->eases);
    memcpy(out->reads0, s_reads, s_n_reads + 1);
    out->tree[0] = out->taps[0] = '\0';
    tree((void *) rig_screen(), out->tree);
    tree(rig_overlay(), out->tree);
    trace_reset();
    int built = lumilang_builds_debug();
    const void *screen = rig_screen();
    rig_load(doc, s1, &rep);
    out->rebuilt = lumilang_builds_debug() != built || rig_screen() != screen;
    out->patch_rows = rig_rows_in((void *) rig_screen());
    memcpy(out->reads1, s_reads, s_n_reads + 1);
    listen_events(on_emit, on_value);
    tap_all(out->taps);
    listen_events(NULL, NULL);
}

/* The smallest node ceiling `doc` renders under, as lumilang_set_max_nodes() sets it; -1 past 2048. */
static int ceiling(const char *doc, const char *st)
{
    lumilang_report_t rep;
    int lo = 1, hi = 2048;
    world();
    lumilang_set_max_nodes(hi);
    s_n_reads = 0;   /* a build under a ceiling reads state until the record past it: each traced from the start */
    if (lumilang_load(doc, st, &rep) != ESP_OK) return -1;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        world();
        lumilang_set_max_nodes(mid);
        s_n_reads = 0;
        if (lumilang_load(doc, st, &rep) == ESP_OK) hi = mid;
        else lo = mid + 1;
    }
    lumilang_set_max_nodes(0);
    return lo;
}

static char got[256];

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

/* `what` checked, unless LUMILANG_KNOWN names it (a `doc: check` line, test_lumilang_templates.py's KNOWN): then it must fail,
 * and one that holds again is a failure until its line goes. */
static void hold(const char *what, bool ok)
{
    const char *known = getenv("LUMILANG_KNOWN"), *at = known ? strstr(known, what) : NULL;
    size_t length = strlen(what);
    if (!at || (at != known && at[-1] != '\n') || (at[length] && at[length] != '\n')) {
        expect(what, ok);
        return;
    }
    start(what);
    if (ok) {
        broke("holds now: drop it from KNOWN in test_lumilang_templates.py");
        return;
    }
    printf("  known %s\n", what);
    current = NULL;
}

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
    snprintf(got, sizeof got, "template %d records, patch %d, %d ease slots; written out %d, %d, %d",
             s_tpl.nodes, s_tpl.fast, s_tpl.eases, s_wide.nodes, s_wide.fast, s_wide.eases);
    snprintf(what, sizeof what, "%s: the same records, patch path and ease slots", name);
    expect(what, s_tpl.nodes == s_wide.nodes && s_tpl.fast == s_wide.fast && s_tpl.eases == s_wide.eases
                 && s_tpl.nodes > 0);
    if (s_reads_cut) snprintf(got, sizeof got, "the read trace overflowed READS");
    snprintf(what, sizeof what, "%s: the same state keys read, in order, building", name);
    hold(what, same_reads(s_tpl.reads0, s_wide.reads0) && !s_reads_cut);
    snprintf(what, sizeof what, "%s: the same state keys read, patching", name);
    hold(what, same_reads(s_tpl.reads1, s_wide.reads1) && !s_reads_cut);
    snprintf(got, sizeof got, "template %s (%d rows), written out %s (%d rows)",
             s_tpl.rebuilt ? "rebuilt" : "patched", s_tpl.patch_rows,
             s_wide.rebuilt ? "rebuilt" : "patched", s_wide.patch_rows);
    snprintf(what, sizeof what, "%s: the state change patches as the written-out document does", name);
    expect(what, s_tpl.rebuilt == s_wide.rebuilt && s_tpl.patch_rows == s_wide.patch_rows);
    snprintf(what, sizeof what, "%s: every record's id and verbs, and which one a drag takes", name);
    expect(what, same_reads(s_tpl.tree, s_wide.tree));
    snprintf(what, sizeof what, "%s: every tap and drag emits and leaves what the written-out one does", name);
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
    return tally() || !checks;
}
