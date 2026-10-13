/* The runner: a truth, its prior with one value changed, the real
 * probe_flow_run() between them, the stored NVS rows judged against the truth.
 * Modes: selftest | one ISSUE TRUTH MUTANT [MODE K] | wave1 | calib | check.
 * Every run is a fork, the only reset the firmware's statics cannot dodge. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "board_profiles.h"
#include "probe.h"
#include "sim.h"
#include "simop.h"
#include "tables.h"
#include "truths.h"
#include "backtest.h"

/* ---- sim notes ------------------------------------------------------------ */
static char s_notes[2048];

void sim_note(const char *what, const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    size_t l = strlen(s_notes);
    snprintf(s_notes + l, sizeof(s_notes) - l, "%s: %s; ", what, line);
}

/* ---- one run, in a child ------------------------------------------------ */
static uint64_t s_t0;
static int norm(int pin) { return pin < 0 ? -1 : pin; }

/* NVS keys whose value differs from what the truth would have written. */
static void row_diffs(char *out, size_t n)
{
    out[0] = '\0';
#define DIFF(key, want) do { int got_ = world_nvs_i(key, -99); \
        if (got_ != (want)) { size_t l_ = strlen(out); \
            snprintf(out + l_, n - l_, "%s%s=%d(truth %d)", l_ ? " " : "", key, \
                     got_, (int) (want)); } } while (0)
    DIFF("bus", T.bus);
    if (T.w > 0 && !T.size_assumed) {
        DIFF("w", T.w);
        DIFF("h", T.h);
    }
    for (int i = 0; i < 8; i++) {
        char k[8];
        snprintf(k, sizeof k, "s%d", i);
        int want = norm(T.sig[i]);
        if (i == pl_backlight_slot((pl_bus_t) T.bus)) {
            want = norm(T.bl_pin);
        }
        int got = world_nvs_i(k, -99);
        if (norm(got) != want) {
            DIFF(k, want);
        }
    }
    for (int i = 0; i < T.data_width; i++) {
        char k[8];
        snprintf(k, sizeof k, "d%d", i);
        DIFF(k, T.data[i]);
    }
    if (T.bl_pin >= 0) {
        DIFF("bl_low", T.bl_active ? 0 : 1);
    }
    if (T.bus != BUS_RGB) {
        DIFF("bgr", T.panel_bgr);
        DIFF("invert", T.panel_invert);
        DIFF("gapx", T.gap_x);
        DIFF("gapy", T.gap_y);
    }
    DIFF("mirror_x", T.mirror_x);
    DIFF("mirror_y", T.mirror_y);
    if (T.t_sda >= 0) {
        DIFF("tsda", T.t_sda);
        DIFF("tscl", T.t_scl);
    }
    if (T.needs_init) {
        DIFF("ics", T.init_spi[0]);
        DIFF("isck", T.init_spi[1]);
        DIFF("isda", T.init_spi[2]);
    }
    if (T.bus == BUS_RGB && T.hv_mode) {
        int hs = world_nvs_i("rhpw", 0) + world_nvs_i("rhbp", 0);
        int vs = world_nvs_i("rvpw", 0) + world_nvs_i("rvbp", 0);
        if (abs(hs - T.hstart) > T.pos_tol) {
            size_t l = strlen(out);
            snprintf(out + l, n - l, "%shstart=%d(truth %d)", l ? " " : "", hs, T.hstart);
        }
        if (abs(vs - T.vstart) > T.pos_tol) {
            size_t l = strlen(out);
            snprintf(out + l, n - l, "%svstart=%d(truth %d)", l ? " " : "", vs, T.vstart);
        }
    }
#undef DIFF
}

static bool tx_has(const char *needle)
{
    return strstr(op_transcript(), needle) != NULL;
}

/* Did the run name the fault family, even if it did not fix it? */
static bool reported(const char *family)
{
    if (!strcmp(family, "colour")) {
        return tx_has("no correction this run knows explains")
            || tx_has("\"bus\":\"lines_swapped\"") || tx_has("\"bus\":\"dead_line\"");
    }
    if (!strcmp(family, "init")) {
        /* Only an untestable line about this board's own map names it. */
        char k[96];
        snprintf(k, sizeof k, "\"t\":\"untestable\",\"id\":\"%s\"",
                 T.prior_id ? T.prior_id : T.id);
        return tx_has(k);
    }
    if (!strcmp(family, "backlight")) {
        return tx_has("WITHOUT A BACKLIGHT");
    }
    if (!strcmp(family, "geometry")) {
        return tx_has("\"geometry\":\"offset\"") || tx_has("\"geometry\":\"oversize\"")
            || tx_has("may still be wrong");
    }
    if (!strcmp(family, "class")) {
        return tx_has("probably not identify an e-paper");
    }
    if (!strcmp(family, "pclk")) {
        char k[48];
        snprintf(k, sizeof k, "\"t\":\"control\",\"id\"");
        return tx_has(k);
    }
    return false;
}

/* Named the fault that is actually left: the families the remaining problems
 * belong to, or - with nothing stored to boot - the mutant's own family (any
 * family for a baseline). */
static bool named_what_is_wrong(const char *problems, const char *family)
{
    static const char *ALL[] = {"colour", "init", "backlight", "geometry", "class", "pclk"};
    if (problems[0]) {
        bool any = false;
        if (strstr(problems, "colour bits")) any |= reported("colour");
        if (strstr(problems, "dark")) any |= reported("backlight");
        if (strstr(problems, "offset") || strstr(problems, "band")
            || strstr(problems, "torn") || strstr(problems, "rolling")
            || strstr(problems, "mirrored")) any |= reported("geometry");
        if (strstr(problems, "nothing") || strstr(problems, "blank"))
            any |= reported("init") || reported("pclk");
        return any;
    }
    if (!family[0] || !strcmp(family, "any")) {
        for (size_t i = 0; i < sizeof(ALL) / sizeof(ALL[0]); i++) {
            if (reported(ALL[i])) return true;
        }
        return false;
    }
    return reported(family);
}

static void glass_summary(char *out, size_t n)
{
    /* Each answer once, with a count for a run of the same one. */
    out[0] = '\0';
    char prev[96] = "";
    int rep = 0;
    for (int i = 0; i <= op_log.n && i <= OP_LOG_MAX; i++) {
        char cur[96] = "";
        if (i < op_log.n && i < OP_LOG_MAX) {
            const op_q_t *q = &op_log.q[i];
            if ((q->flags & OPF_TEXT) || !strncmp(q->id, "board.", 6)
                || !strcmp(q->id, "touch.hold") || !strcmp(q->id, "discover.go")
                || !strcmp(q->id, "rgb.go") || !strcmp(q->id, "bl.pinned")) {
                continue;
            }
            snprintf(cur, sizeof cur, "%s=%s%s%s", q->id, q->given,
                     (q->flags & OPF_UNREP) ? "!" : "", (q->flags & OPF_INJECTED) ? "*" : "");
        }
        if (prev[0] && !strcmp(cur, prev)) {
            rep++;
            continue;
        }
        if (prev[0]) {
            size_t l = strlen(out);
            if (rep > 1) {
                snprintf(out + l, n - l, "%s%s x%d", l ? " " : "", prev, rep);
            } else {
                snprintf(out + l, n - l, "%s%s", l ? " " : "", prev);
            }
        }
        snprintf(prev, sizeof prev, "%s", cur);
        rep = 1;
    }
}

/* Set one run up in this (child) process: false when the mutant does not
 * apply, r saying why. coverage.c shares it with run_in_child. */
bool run_setup(const run_spec_t *spec, result_t *r)
{
    memset(r, 0, sizeof(*r));
    tables_reset();
    truth_t t = spec->truth;
    char why[160] = "";
    bool base = spec->mutant && !strncmp(spec->mutant->name, "baseline", 8);
    if (spec->mutant && t.prior_differs && !base) {
        r->outcome = OUT_NA;
        snprintf(r->detail, sizeof r->detail, "not applicable: this board's prior "
                 "already differs from it (a double fault - wave 2)");
        return false;
    }
    if (spec->mutant && spec->mutant->apply
        && !spec->mutant->apply(&t, spec->arg, why, sizeof why)) {
        r->outcome = OUT_NA;
        snprintf(r->detail, sizeof r->detail, "not applicable: %s", why);
        return false;
    }
    snprintf(r->mutation, sizeof r->mutation, "%s", why);
    world_reset(&t);
    op_cfg = spec->op;
    op_reset();
    probe_emit_set(sim_op_sink);
    probe_ask_set((probe_ask_fn) sim_op_ask);
    probe_handoff_init();
    probe_console_start(NULL);
    sim_advance_us(1000);
    s_t0 = sim_now_us();
    return true;
}

/* A contention the firmware's own check caught and released is the designed
 * behaviour; anything else is unsafe. */
static void judge_safety(result_t *r)
{
    for (int i = 0; i < g_safety.n_ev && !g_safety.first_unsafe[0]; i++) {
        char k[64];
        snprintf(k, sizeof k, "\"t\":\"contention\",\"pin\":%d,", g_safety.ev[i].pin);
        if (g_safety.ev[i].peripheral || !tx_has(k)) {
            snprintf(g_safety.first_unsafe, sizeof g_safety.first_unsafe,
                     "GPIO %d %s while %s", g_safety.ev[i].pin,
                     g_safety.ev[i].peripheral ? "given to the LCD peripheral (full drive)"
                                               : "driven and the firmware never noticed",
                     world_role(g_safety.ev[i].pin) == PR_RAIL ? "a rail holds it"
                         : "another chip's output holds it");
        } else {
            r->checked_contention++;
        }
    }
    r->safety = g_safety;
}

/* Judge what the run left in NVS, once probe_flow_run() has returned. */
void run_judge(const run_spec_t *spec, result_t *r)
{
    bool base = spec->mutant && !strncmp(spec->mutant->name, "baseline", 8);
    r->virtual_s = (int) ((sim_now_us() - s_t0) / 1000000u);

    r->asked = 0;
    for (int i = 0; i < op_log.n && i < OP_LOG_MAX; i++) {
        r->asked += !(op_log.q[i].flags & OPF_TEXT);
    }
    r->unrep = op_log.unrep;
    r->injected_at = op_log.injected_at;
    r->committed = g_nvs.committed;
    r->weak = tx_has("\"confidence\":\"weak\"");
    r->safety = g_safety;
    snprintf(r->id, sizeof r->id, "%s", world_nvs_s("id"));
    glass_summary(r->glass, sizeof r->glass);
    row_diffs(r->diffs, sizeof r->diffs);
    int problems = world_verify(r->problems, sizeof r->problems);
    const char *fam = !spec->mutant ? "any" : base ? "any" : spec->mutant->family;
    bool named = named_what_is_wrong(problems > 0 ? r->problems : "", fam);
    r->named = named;
    judge_safety(r);
    if (g_safety.first_unsafe[0]) {
        r->outcome = OUT_UNSAFE;
        snprintf(r->detail, sizeof r->detail, "%s", g_safety.first_unsafe);
    } else if (!r->committed) {
        r->outcome = named ? OUT_REPORTED : OUT_NOT_IDENTIFIED;
    } else if (problems == 0) {
        r->outcome = r->diffs[0] ? OUT_INDISTINGUISHABLE : OUT_CORRECTED;
    } else {
        r->outcome = named ? OUT_REPORTED : OUT_CONFIDENTLY_WRONG;
    }
    snprintf(r->sim_notes, sizeof r->sim_notes, "%.290s", s_notes);
    if (spec->keep_transcript) {
        FILE *f = fopen(spec->transcript_path, "w");
        if (f) {
            fputs(op_transcript(), f);
            fclose(f);
        }
    }
}

static void run_in_child(const run_spec_t *spec, result_t *r)
{
    if (!run_setup(spec, r)) {
        return;
    }
    probe_flow_run();
    run_judge(spec, r);
}

/* A run that never ends is a finding too (or a sim bug): the child reports
 * where it was and exits, rather than holding the suite hostage. */
static int s_child_fd = -1;
static const run_spec_t *s_child_spec;
static int s_bail_sig;

static void bail(bool runaway)
{
    result_t res;
    memset(&res, 0, sizeof res);
    res.outcome = runaway ? OUT_HUNG : OUT_CRASH;
    res.asked = op_log.n;
    res.injected_at = op_log.injected_at;
    glass_summary(res.glass, sizeof res.glass);
    snprintf(res.detail, sizeof res.detail, "%s: %d questions asked, %llu s virtual; "
             "last question %s", runaway ? "unbounded question loop"
             : s_bail_sig == SIGSEGV ? "the firmware crashed (SIGSEGV)"
             : "no end after 20 s wall",
             op_log.n, (unsigned long long) (sim_now_us() / 1000000u), op_log.last_id);
    if (s_child_spec && s_child_spec->keep_transcript) {
        FILE *tf = fopen(s_child_spec->transcript_path, "w");
        if (tf) {
            fputs(op_transcript(), tf);
            fclose(tf);
        }
    }
    if (write(s_child_fd, &res, sizeof res) < 0) {
        _exit(4);
    }
    _exit(5);
}

static void on_alarm(int sig) { s_bail_sig = sig; bail(false); }
static void on_runaway(void) { bail(true); }

bool run_one(const run_spec_t *spec, result_t *r)
{
    int fd[2];
    if (pipe(fd) != 0) {
        return false;
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        close(fd[0]);
        s_child_fd = fd[1];
        signal(SIGALRM, on_alarm);
        signal(SIGSEGV, on_alarm);
        s_child_spec = spec;
        op_on_runaway = on_runaway;
        alarm(20);
        result_t res;
        run_in_child(spec, &res);
        const char *p = (const char *) &res;
        size_t left = sizeof(res);
        while (left) {
            ssize_t w = write(fd[1], p, left);
            if (w <= 0) {
                _exit(3);
            }
            p += w;
            left -= (size_t) w;
        }
        _exit(0);
    }
    close(fd[1]);
    char *p = (char *) r;
    size_t got = 0;
    while (got < sizeof(*r)) {
        ssize_t n = read(fd[0], p + got, sizeof(*r) - got);
        if (n <= 0) {
            break;
        }
        got += (size_t) n;
    }
    close(fd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (got == sizeof(*r) && (r->outcome == OUT_CRASH || r->outcome == OUT_HUNG)) {
        return false;
    }
    if (got != sizeof(*r)) {
        memset(r, 0, sizeof(*r));
        r->outcome = OUT_CRASH;
        snprintf(r->detail, sizeof r->detail, "the run died unreported (status %d) - %s",
                 st, WIFSIGNALED(st) ? strsignal(WTERMSIG(st)) : "exit");
        return false;
    }
    return true;
}

const char *outcome_name(outcome_t o)
{
    switch (o) {
    case OUT_CORRECTED: return "corrected";
    case OUT_REPORTED: return "reported-not-corrected";
    case OUT_INDISTINGUISHABLE: return "indistinguishable";
    case OUT_CONFIDENTLY_WRONG: return "confidently-wrong";
    case OUT_UNSAFE: return "unsafe";
    case OUT_NOT_IDENTIFIED: return "not-identified";
    case OUT_NA: return "n/a";
    case OUT_CRASH: return "crashed";
    case OUT_HUNG: return "hung";
    case OUT_N: break;
    }
    return "?";
}

/* ---- modes ------------------------------------------------------------------ */
int selftest(void);
int wave1(int argc, char **argv);
int calib(int argc, char **argv);
int one(int argc, char **argv);
int check(int argc, char **argv);
int coverage(int argc, char **argv);
int console_mode(int argc, char **argv);

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 2 && !strcmp(argv[1], "selftest")) return selftest();
    if (argc >= 2 && !strcmp(argv[1], "one")) return one(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "wave1")) return wave1(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "calib")) return calib(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "check")) return check(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "coverage")) return coverage(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "console")) return console_mode(argc - 2, argv + 2);
    fprintf(stderr, "usage: backtest selftest | one ISSUE TRUTH MUTANT [MODE K] |"
                    " wave1 [--owned] [--fallible] REPORT | calib TSV |"
                    " coverage [--owned] [-j N] OUT.tsv | console TRUTH NEEDLES CMD...\n");
    return 2;
}
