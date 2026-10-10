/* wave1: every wave-1 mutant over every truth it applies to, the fallible
 * operator over the owned boards, and the report (probe/test/backtest-report.md).
 *
 * Nothing is capped silently: a truth a mutant does not apply to is counted
 * as n/a with its reason, and every list that is shortened says how many it
 * left out. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "backtest.h"
#include "board_profiles.h"
#include "tables.h"
#include "truths.h"

#define MAX_TRUTHS 200
#define MAX_ROWS   12000

typedef struct {
    int mutant;          /* index into MUTANTS */
    int truth;           /* index into s_truths */
    bool owned;
    op_cfg_t op;
    result_t r;
} row_t;

static truth_t s_truths[MAX_TRUTHS];
static bool s_owned_flag[MAX_TRUTHS];
static int s_nt, s_n_owned;
static row_t *s_rows;
static int s_nrows;

static const char *ISSUE_TITLE[7] = {
    "", "Colour data-line order wrong", "Panel needs a controller init the map doesn't send",
    "Backlight pin or polarity wrong", "Wrong resolution / porches",
    "Wrong panel class (e-paper treated as LCD)", "pclk pin varies within a family",
};

static bool applies(const mutant_t *m, const truth_t *t)
{
    const char *a = m->applies;
    if (t->no_driver && !t->epaper) {
        return false;             /* listed in the report, not run */
    }
    if (!strcmp(a, "rgb+i80")) return t->bus == BUS_RGB || t->bus == BUS_I80;
    if (!strcmp(a, "st7701")) return t->bus == BUS_RGB && t->needs_init;
    if (!strcmp(a, "lcd")) return !t->epaper && t->bl_pin >= 0;
    if (!strcmp(a, "rgb") || !strcmp(a, "rgb(hv)") || !strcmp(a, "rgb(as hv)"))
        return t->bus == BUS_RGB;
    if (!strcmp(a, "epaper")) return t->epaper;
    return false;
}

/* coverage.c: wave 1's truth sets, and covmutants.c's for issue 7. */
bool mutant_applies(const mutant_t *m, const truth_t *t)
{
    return m->issue == 7 ? cov_applies(m, t) : applies(m, t);
}

static void load_truths(bool owned_only)
{
    tables_reset();
    s_nt = truths_owned(s_truths, MAX_TRUTHS);
    s_n_owned = s_nt;
    for (int i = 0; i < s_nt; i++) s_owned_flag[i] = true;
    if (owned_only) {
        return;
    }
    for (int i = 0; i < rom_candidate_count() && s_nt < MAX_TRUTHS; i++) {
        const probe_candidate_t *c = rom_candidate_at(i);
        bool dup = false;
        for (int k = 0; k < s_n_owned; k++) dup |= !strcmp(s_truths[k].id, c->id);
        if (dup) continue;
        if (truth_from_candidate(c, PR_BL_GATE, &s_truths[s_nt])) {
            s_owned_flag[s_nt] = false;
            s_nt++;
        }
    }
}

static row_t *add_row(int m, int t, const op_cfg_t *op)
{
    if (s_nrows >= MAX_ROWS) {
        fprintf(stderr, "wave1: more than %d runs - raise MAX_ROWS\n", MAX_ROWS);
        exit(3);
    }
    row_t *r = &s_rows[s_nrows++];
    memset(r, 0, sizeof(*r));
    r->mutant = m;
    r->truth = t;
    r->owned = s_owned_flag[t];
    r->op = *op;
    run_spec_t spec;
    memset(&spec, 0, sizeof spec);
    spec.truth = s_truths[t];
    spec.mutant = &MUTANTS[m];
    spec.arg = MUTANTS[m].arg;
    spec.op = *op;
    run_one(&spec, &r->r);
    return r;
}

/* ---- predictions.tsv ---------------------------------------------------------- */
typedef struct { int issue; char mutant[48], truths[24], symptom[300], question[200],
                 outcome[200]; } pred_t;
static pred_t s_pred[64];
static int s_npred;

static void load_predictions(void)
{
    FILE *f = fopen("predictions.tsv", "r");
    if (!f) {
        fprintf(stderr, "wave1: predictions.tsv missing - run from probe/test/host\n");
        exit(2);
    }
    char line[1200];
    while (fgets(line, sizeof line, f) && s_npred < 64) {
        if (line[0] == '#' || !strncmp(line, "issue\t", 6)) continue;
        line[strcspn(line, "\n")] = '\0';
        pred_t *p = &s_pred[s_npred];
        char *fld[6] = {0};
        int nf = 0;
        for (char *tok = line; nf < 6; ) {
            fld[nf++] = tok;
            char *tab = strchr(tok, '\t');
            if (!tab) break;
            *tab = '\0';
            tok = tab + 1;
        }
        if (nf < 6) continue;
        p->issue = atoi(fld[0]);
        snprintf(p->mutant, sizeof p->mutant, "%s", fld[1]);
        snprintf(p->truths, sizeof p->truths, "%s", fld[2]);
        snprintf(p->symptom, sizeof p->symptom, "%s", fld[3]);
        snprintf(p->question, sizeof p->question, "%s", fld[4]);
        snprintf(p->outcome, sizeof p->outcome, "%s", fld[5]);
        s_npred++;
    }
    fclose(f);
}

/* The prediction for a mutant on a kind of truth: exact mutant name first,
 * then the name without its +retained / /pinned / (box) qualifier. */
static const pred_t *prediction(int issue, const char *mutant, const truth_t *t)
{
    char base[64];
    snprintf(base, sizeof base, "%s", mutant);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < s_npred; i++) {
            const pred_t *p = &s_pred[i];
            if (p->issue != issue || strcmp(p->mutant, base)) continue;
            if (!strcmp(p->truths, "i80") && t->bus != BUS_I80) continue;
            if (!strcmp(p->truths, "rgb") && t->bus != BUS_RGB && issue == 1) continue;
            return p;
        }
        char *cut = strpbrk(base, "+/");
        if (!cut) cut = strstr(base, "(no");
        if (!cut) {
            cut = strchr(base, '(');
        }
        if (cut) *cut = '\0';
        else break;
    }
    return NULL;
}

/* ---- report ------------------------------------------------------------------- */
static void md_escape(FILE *f, const char *s)
{
    for (; *s; s++) {
        if (*s == '|') fputs("\\|", f);
        else if (*s == '\n') fputc(' ', f);
        else fputc(*s, f);
    }
}

static int count(int issue, outcome_t o, bool owned_only, bool truthful_only)
{
    int n = 0;
    for (int i = 0; i < s_nrows; i++) {
        row_t *r = &s_rows[i];
        if (MUTANTS[r->mutant].issue != issue || r->r.outcome != o) continue;
        if (owned_only && !r->owned) continue;
        if (truthful_only && r->op.mode != OP_TRUTHFUL) continue;
        n++;
    }
    return n;
}

static const outcome_t SHOW[] = {OUT_CORRECTED, OUT_REPORTED, OUT_INDISTINGUISHABLE,
                                 OUT_CONFIDENTLY_WRONG, OUT_UNSAFE, OUT_NOT_IDENTIFIED,
                                 OUT_HUNG, OUT_NA, OUT_CRASH};
#define NSHOW ((int) (sizeof(SHOW) / sizeof(SHOW[0])))

static void outcome_counts_table(FILE *f, bool owned_only)
{
    fprintf(f, "| issue |");
    for (int k = 0; k < NSHOW; k++) fprintf(f, " %s |", outcome_name(SHOW[k]));
    fprintf(f, "\n|---|");
    for (int k = 0; k < NSHOW; k++) fprintf(f, "---|");
    fprintf(f, "\n");
    for (int is = 1; is <= 6; is++) {
        fprintf(f, "| %d %s |", is, ISSUE_TITLE[is]);
        for (int k = 0; k < NSHOW; k++) {
            fprintf(f, " %d |", count(is, SHOW[k], owned_only, true));
        }
        fprintf(f, "\n");
    }
}

static void row_detail(FILE *f, const row_t *r)
{
    const mutant_t *m = &MUTANTS[r->mutant];
    const truth_t *t = &s_truths[r->truth];
    const pred_t *p = prediction(m->issue, m->name, t);
    fprintf(f, "| %s | %s | ", t->id, m->name);
    md_escape(f, p ? p->symptom : "(no prediction written)");
    fprintf(f, " / **");
    md_escape(f, p ? p->outcome : "-");
    fprintf(f, "** | ");
    md_escape(f, r->r.mutation);
    fprintf(f, "; saw: ");
    md_escape(f, r->r.glass[0] ? r->r.glass : "(no glass questions)");
    fprintf(f, " | %d | **%s**%s | ", r->r.asked, outcome_name(r->r.outcome),
            r->r.weak ? " (weak verdict)" : "");
    if (r->r.outcome == OUT_NA || r->r.outcome == OUT_CRASH || r->r.outcome == OUT_UNSAFE) {
        md_escape(f, r->r.detail);
    } else {
        if (r->r.problems[0]) {
            fprintf(f, "seen wrong: ");
            md_escape(f, r->r.problems);
        }
        if (r->r.diffs[0] && r->r.committed) {
            fprintf(f, "%sNVS: ", r->r.problems[0] ? "; " : "");
            md_escape(f, r->r.diffs);
        }
        if (!r->r.committed) {
            fprintf(f, "%snothing stored", r->r.problems[0] ? "; " : "");
        }
    }
    if (r->r.unrep) {
        fprintf(f, "; %d unrepresentable answer(s)", r->r.unrep);
    }
    fprintf(f, " |\n");
}

/* The baseline row a mutant is judged against: same issue, same variant. */
static int baseline_of(int m)
{
    const char *name = MUTANTS[m].name;
    char want[48] = "baseline";
    if (strstr(name, "+retained")) strcat(want, "+retained");
    if (strstr(name, "/pinned")) strcat(want, "/pinned");
    for (int k = 0; k < N_MUTANTS; k++) {
        if (MUTANTS[k].issue == MUTANTS[m].issue && !strcmp(MUTANTS[k].name, want)) {
            return k;
        }
    }
    return -1;
}

static outcome_t truthful_outcome(int m, int t)
{
    for (int i = 0; i < s_nrows; i++) {
        if (s_rows[i].mutant == m && s_rows[i].truth == t && s_rows[i].op.mode == OP_TRUTHFUL) {
            return s_rows[i].r.outcome;
        }
    }
    return OUT_N;
}

static void corpus_summary(FILE *f, int issue)
{
    fprintf(f, "\nCorpus truths (every corpus map the sim can stand up as a board). The "
               "last column counts only truths whose own baseline came out corrected, so a "
               "mutant is not blamed for a board the probe cannot reach anyway "
               "(corrected/reported/indistinguishable/confidently-wrong/unsafe/"
               "not-identified-or-hung):\n\n"
               "| mutant | runs | corrected | reported | indisting. | conf.-wrong | unsafe | "
               "not-ident. or hung | n/a | confidently-wrong / unsafe / crashed truths | on baseline-corrected truths |\n"
               "|---|---|---|---|---|---|---|---|---|---|---|\n");
    for (int m = 0; m < N_MUTANTS; m++) {
        if (MUTANTS[m].issue != issue) continue;
        int c[OUT_N] = {0}, runs = 0, b[OUT_N] = {0};
        int bm = baseline_of(m);
        char ids[700] = "";
        int listed = 0, more = 0;
        for (int i = 0; i < s_nrows; i++) {
            row_t *r = &s_rows[i];
            if (r->mutant != m || r->owned || r->op.mode != OP_TRUTHFUL) continue;
            runs++;
            c[r->r.outcome]++;
            if (bm >= 0 && truthful_outcome(bm, r->truth) == OUT_CORRECTED) {
                b[r->r.outcome]++;
            }
            if (r->r.outcome == OUT_CONFIDENTLY_WRONG || r->r.outcome == OUT_UNSAFE
                || r->r.outcome == OUT_CRASH) {
                if (listed < 8) {
                    size_t l = strlen(ids);
                    snprintf(ids + l, sizeof ids - l, "%s%s%s", l ? ", " : "",
                             s_truths[r->truth].id,
                             r->r.outcome == OUT_CRASH ? " (crashed)" : "");
                    listed++;
                } else {
                    more++;
                }
            }
        }
        if (!runs) continue;
        fprintf(f, "| %s | %d | %d | %d | %d | %d | %d | %d | %d | %s%s | %d/%d/%d/%d/%d/%d |\n",
                MUTANTS[m].name, runs, c[OUT_CORRECTED], c[OUT_REPORTED],
                c[OUT_INDISTINGUISHABLE], c[OUT_CONFIDENTLY_WRONG], c[OUT_UNSAFE],
                c[OUT_NOT_IDENTIFIED] + c[OUT_HUNG], c[OUT_NA], ids,
                more ? " ..." : "", b[OUT_CORRECTED], b[OUT_REPORTED],
                b[OUT_INDISTINGUISHABLE], b[OUT_CONFIDENTLY_WRONG], b[OUT_UNSAFE],
                b[OUT_NOT_IDENTIFIED] + b[OUT_HUNG]);
        if (more) {
            fprintf(f, "|  |  |  |  |  |  |  |  |  | (and %d more: build/wave1-detail.tsv"
                       " after `make report`) |  |\n", more);
        }
    }
}

static void fallible_section(FILE *f)
{
    fprintf(f, "\n## Fallible operator\n\nOwned boards only, on the baseline and on every "
               "mutant of each issue: one wrong answer, one \"again\", one timeout and one "
               "answer about the previous look, injected at every question position k of "
               "the truthful run. A wrong answer is the next observation option in the "
               "list (controls and the escape skipped); consent questions are never "
               "answered wrongly (a decline is not a misreading) and the next question "
               "takes the injection instead.\n\n"
               "| issue | variant | runs | corrected | reported | indisting. | conf.-wrong | "
               "unsafe | not-ident. | hung | worse than truthful, at (truth, mutant, k) |\n"
               "|---|---|---|---|---|---|---|---|---|---|---|\n");
    static const char *VN[] = {"truthful", "wrong", "again", "timeout", "stale look"};
    for (int is = 1; is <= 6; is++) {
        for (int v = OP_WRONG; v <= OP_STALE; v++) {
            int c[OUT_N] = {0}, runs = 0;
            char worse[600] = "";
            int nworse = 0;
            for (int i = 0; i < s_nrows; i++) {
                row_t *r = &s_rows[i];
                if (MUTANTS[r->mutant].issue != is || (int) r->op.mode != v) continue;
                runs++;
                c[r->r.outcome]++;
                /* The truthful run of the same pair. */
                outcome_t base = OUT_N;
                for (int j = 0; j < s_nrows; j++) {
                    row_t *b = &s_rows[j];
                    if (b->mutant == r->mutant && b->truth == r->truth
                        && b->op.mode == OP_TRUTHFUL) {
                        base = b->r.outcome;
                    }
                }
                bool bad = (r->r.outcome == OUT_CONFIDENTLY_WRONG || r->r.outcome == OUT_UNSAFE
                            || r->r.outcome == OUT_HUNG) && base != r->r.outcome;
                if (bad) {
                    if (nworse < 6) {
                        size_t l = strlen(worse);
                        snprintf(worse + l, sizeof worse - l, "%s(%s, %s, %d: %s)",
                                 l ? " " : "", s_truths[r->truth].id,
                                 MUTANTS[r->mutant].name, r->r.injected_at,
                                 outcome_name(r->r.outcome));
                    }
                    nworse++;
                }
            }
            if (!runs) continue;
            fprintf(f, "| %d | %s | %d | %d | %d | %d | %d | %d | %d | %d | %s%s |\n", is,
                    VN[v], runs, c[OUT_CORRECTED], c[OUT_REPORTED], c[OUT_INDISTINGUISHABLE],
                    c[OUT_CONFIDENTLY_WRONG], c[OUT_UNSAFE], c[OUT_NOT_IDENTIFIED],
                    c[OUT_HUNG], worse, nworse > 6 ? " ..." : "");
            if (nworse > 6) {
                fprintf(f, "|  |  |  |  |  |  |  |  |  |  | %d in all |\n", nworse);
            }
        }
    }
}

static void include_file(FILE *f, const char *path)
{
    FILE *in = fopen(path, "r");
    if (!in) {
        fprintf(f, "\n(%s was not found when this report was generated.)\n", path);
        return;
    }
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        fwrite(buf, 1, n, f);
    }
    fclose(in);
}

static void write_report(const char *path, bool owned_only, bool fallible,
                         double wall_s)
{
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(2);
    }
    fprintf(f, "# Probe backtest - wave 1\n\n"
               "Generated by `make -C probe/test/host %s` (%d runs, %.1f s wall). "
               "Each run is the real `probe_flow_run()` (flow.c, discover.c and its four "
               ".inc parts, refine.c, display.c, pins.c, console.c, probe_main.c, "
               "handoff.c, logic.c) built for the host against `probe/test/host/idf/` and "
               "a world model; the outcome is read off the NVS rows the handoff writes, "
               "booted the way `panel/` would boot them. Plan: "
               "`reports/probe-backtest-plan.md` (the owner, 2026-10-07).\n\n",
               owned_only ? "backtest" : "report", s_nrows, wall_s);
    include_file(f, "report-intro.txt");
    if (!owned_only) {
        int nx = 0;
        fprintf(f, "\nCorpus truths not run - a controller this build has no init for: ");
        for (int t = 0; t < s_nt; t++) {
            if (s_truths[t].no_driver && !s_truths[t].epaper) {
                fprintf(f, "%s%s (%s)", nx++ ? ", " : "", s_truths[t].id,
                        s_truths[t].controller);
            }
        }
        fprintf(f, " - %d in all. Corpus maps the sim cannot stand up at all (a pin "
                   "neither chip has, or a bus no build drives) are not truths: %d of %d "
                   "candidates became truths.\n", nx, s_nt - s_n_owned, rom_candidate_count());
    }
    fprintf(f, "\n## Outcome counts, truthful operator\n\nOwned boards:\n\n");
    outcome_counts_table(f, true);
    if (!owned_only) {
        fprintf(f, "\nOwned boards and corpus truths together:\n\n");
        outcome_counts_table(f, false);
    }
    for (int is = 1; is <= 6; is++) {
        fprintf(f, "\n## Issue %d: %s\n\n", is, ISSUE_TITLE[is]);
        fprintf(f, "| truth | mutant | predicted symptom / **outcome** (hand-written "
                   "first) | simulated: change; what the operator saw | questions | "
                   "outcome | what is wrong after the handoff |\n|---|---|---|---|---|---|---|\n");
        int na = 0;
        char na_ids[400] = "";
        for (int i = 0; i < s_nrows; i++) {
            row_t *r = &s_rows[i];
            if (MUTANTS[r->mutant].issue != is || !r->owned || r->op.mode != OP_TRUTHFUL) continue;
            if (r->r.outcome == OUT_NA) {
                if (na < 12) {
                    size_t l = strlen(na_ids);
                    snprintf(na_ids + l, sizeof na_ids - l, "%s%s/%s", l ? ", " : "",
                             s_truths[r->truth].id, MUTANTS[r->mutant].name);
                }
                na++;
                continue;
            }
            row_detail(f, r);
        }
        if (na) {
            fprintf(f, "\nNot applicable on owned boards (%d): %s%s.\n", na, na_ids,
                    na > 12 ? ", ..." : "");
        }
        if (!owned_only) {
            corpus_summary(f, is);
        }
    }
    if (fallible) {
        fallible_section(f);
    }
    include_file(f, "build/report-calibration.txt");
    include_file(f, "report-findings.txt");
    fclose(f);
}

static void write_detail(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "issue\ttruth\towned\tmutant\top_mode\top_k\toutcome\tasked\tcommitted\tweak\t"
               "mutation\tglass\tproblems\tdiffs\tdetail\n");
    for (int i = 0; i < s_nrows; i++) {
        row_t *r = &s_rows[i];
        fprintf(f, "%d\t%s\t%d\t%s\t%d\t%d\t%s\t%d\t%d\t%d\t%s\t%s\t%s\t%s\t%s\n",
                MUTANTS[r->mutant].issue, s_truths[r->truth].id, r->owned,
                MUTANTS[r->mutant].name, (int) r->op.mode, r->op.k,
                outcome_name(r->r.outcome), r->r.asked, r->r.committed, r->r.weak,
                r->r.mutation, r->r.glass, r->r.problems, r->r.diffs, r->r.detail);
    }
    fclose(f);
}

int wave1(int argc, char **argv)
{
    bool owned_only = false, fallible = false;
    const char *out = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--owned")) owned_only = true;
        else if (!strcmp(argv[i], "--fallible")) fallible = true;
        else out = argv[i];
    }
    if (!out) {
        fprintf(stderr, "wave1 [--owned] [--fallible] REPORT.md\n");
        return 2;
    }
    load_predictions();
    load_truths(owned_only);
    s_rows = calloc(MAX_ROWS, sizeof(row_t));
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    op_cfg_t truthful = {.mode = OP_TRUTHFUL, .k = -1};
    for (int m = 0; m < N_MUTANTS; m++) {
        for (int t = 0; t < s_nt; t++) {
            if (!applies(&MUTANTS[m], &s_truths[t])) continue;
            row_t *r = add_row(m, t, &truthful);
            if (fallible && r->owned && r->r.outcome != OUT_NA && r->r.outcome != OUT_CRASH
                && r->r.outcome != OUT_HUNG) {
                int n = r->r.asked;
                for (int v = OP_WRONG; v <= OP_STALE; v++) {
                    for (int k = 0; k < n; k++) {
                        op_cfg_t op = {.mode = (op_mode_t) v, .k = k};
                        add_row(m, t, &op);
                    }
                }
            }
        }
        fprintf(stderr, "  %-32s issue %d: %d runs so far\n", MUTANTS[m].name,
                MUTANTS[m].issue, s_nrows);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double wall = (double) (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    write_report(out, owned_only, fallible, wall);
    write_detail("build/wave1-detail.tsv");      /* every run, one line each */
    int crashes = 0, hung = 0;
    for (int i = 0; i < s_nrows; i++) {
        crashes += s_rows[i].r.outcome == OUT_CRASH;
        hung += s_rows[i].r.outcome == OUT_HUNG;
    }
    fprintf(stderr, "wave1: %d runs in %.1f s, %d sim crashes, %d hung -> %s\n", s_nrows,
            wall, crashes, hung, out);
    return s_nrows ? 0 : 1;
}
