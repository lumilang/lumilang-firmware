/* coverage: what every answer the probe offers does. At each question of a
 * truthful run, one fork per option not given and one for no answer; each
 * fork answers (again while the state holds), then truthfully, and is judged
 * to the end. Per (state, option) it records the next question and hardware,
 * the applied configuration's distance to the truth (cov_dist) before and
 * after, the outcome and questions left: one write() per TSV line, for
 * coverage.py. Questions past BRANCH_K_MAX are counted, not dropped. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "backtest.h"
#include "board_profiles.h"
#include "probe.h"
#include "tables.h"
#include "truths.h"

#define BRANCH_K_MAX 150
/* A fork that asks this many more questions is taken as a loop: no truthful
 * run asks more than 60 in all (the 400 of OP_RUNAWAY costs 400 two-second
 * looks per fork). Recorded as "hung", never silently. */
#define BRANCH_FURTHER_MAX 150
#define MAX_TRUTHS   200

/* ---- output ---------------------------------------------------------------- */
static int s_fd = -1;
static int s_job;

static void rec(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void rec(const char *fmt, ...)
{
    char line[4000];
    va_list ap;
    va_start(ap, fmt);
    int l = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (l < 0) return;
    if (l > (int) sizeof line - 2) l = (int) sizeof line - 2;
    line[l++] = '\n';
    if (write(s_fd, line, (size_t) l) < 0) {
        _exit(9);
    }
}

/* Tabs and newlines out of free text. */
static const char *clean(const char *s, char *buf, size_t n)
{
    size_t i = 0;
    for (; s && *s && i + 1 < n; s++) {
        buf[i++] = (*s == '\t' || *s == '\n' || *s == '\r') ? ' ' : *s;
    }
    buf[i] = '\0';
    return buf;
}

/* ---- hashing ----------------------------------------------------------------- */
static uint64_t fnvs(uint64_t h, const char *s) { return op_fnv(h, s, strlen(s) + 1); }
#define FNV0 1469598103934665603ull

static uint64_t ask_hash(const char *id, const char *q, const probe_option_t *o, size_t n)
{
    uint64_t h = fnvs(fnvs(FNV0, id), q);
    for (size_t i = 0; i < n; i++) {
        h = fnvs(h, o[i].value);
    }
    return h;
}

static uint64_t nvs_hash(void)
{
    uint64_t h = FNV0;
    for (int i = 0; i < g_nvs.n_rows; i++) {
        h = fnvs(h, g_nvs.rows[i].key);
        h = op_fnv(h, &g_nvs.rows[i].i, sizeof g_nvs.rows[i].i);
        h = fnvs(h, g_nvs.rows[i].s);
    }
    return op_fnv(h, &g_nvs.committed, sizeof g_nvs.committed);
}

/* ---- the distance ------------------------------------------------------------ */
typedef struct { double d, max; } dist_t;

static void fld(dist_t *x, bool none, bool wrong, double w)
{
    x->max += w;
    if (none || wrong) x->d += w;
}

static double lines_wrong(const int *got, int n)
{
    int bad = 0;
    for (int j = 0; j < n && j < 16; j++) bad += got[j] != T.data[j];
    return bad;
}

static void dist_rgb(const lcd_state_t *L, bool none, dist_t *x)
{
    fld(x, none, L->de != T.sig[0], 1);
    fld(x, none, L->vsync != T.sig[1], 1);
    fld(x, none, L->hsync != T.sig[2], 1);
    fld(x, none, L->pclk != T.sig[3], 1);
    x->max += T.data_width / 4.0;
    x->d += none ? T.data_width / 4.0 : lines_wrong(L->rgb_data, T.data_width) / 4.0;
    if (!T.size_assumed && T.w > 0) {
        fld(x, none, L->t.h_res != T.w, 1);
        fld(x, none, L->t.v_res != T.h, 1);
    }
    fld(x, none, L->t.pclk_hz > T.pclk_max || L->t.pclk_hz < T.pclk_min, 1);
    fld(x, none, L->t.de_idle_high != T.de_idle_high, 1);
    if (T.hv_mode) {
        int hs = L->t.hsync_pulse_width + L->t.hsync_back_porch;
        int vs = L->t.vsync_pulse_width + L->t.vsync_back_porch;
        fld(x, none, abs(hs - T.hstart) > T.pos_tol, 1);
        fld(x, none, abs(vs - T.vstart) > T.pos_tol, 1);
        fld(x, none, L->t.hsync_idle_low != T.hsync_idle_low
                     || L->t.vsync_idle_low != T.vsync_idle_low, 1);
    }
    if (T.edge_sensitive) fld(x, none, L->t.pclk_active_neg != T.pclk_neg, 1);
    if (T.needs_init) fld(x, none, !world_ctrl_init_now(), 2);
}

static void dist_spi(const lcd_state_t *L, bool none, dist_t *x)
{
    fld(x, none, L->sck != T.sig[0], 1);
    fld(x, none, L->mosi != T.sig[1], 1);
    if (T.sig[3] >= 0) fld(x, none, L->cs != T.sig[3], 1);
    fld(x, none, L->dc != T.sig[4], 1);
    if (T.sig[5] >= 0) fld(x, none, L->rst != T.sig[5], 1);
    if (!T.epaper) fld(x, none, !L->ctrl_ok, 1);           /* controller took its init */
}

static void dist_i80(const lcd_state_t *L, bool none, dist_t *x)
{
    fld(x, none, L->wr != T.sig[0], 1);
    fld(x, none, L->dc != T.sig[2], 1);
    if (T.sig[3] >= 0) fld(x, none, L->cs != T.sig[3], 1);
    if (T.sig[4] >= 0) fld(x, none, L->rst != T.sig[4], 1);
    fld(x, none, L->bus_width != T.data_width, 1);
    x->max += T.data_width / 4.0;
    x->d += none ? T.data_width / 4.0 : lines_wrong(L->data, T.data_width) / 4.0;
    fld(x, none, L->dc_cmd_level != 0, 1);
    fld(x, none, !L->ctrl_ok, 1);
}

/* A configuration (the one on the hardware, or the one last applied), against
 * the truth. */
static dist_t dist_of(const lcd_state_t *L)
{
    dist_t x = {0, 0};
    bool none = !L->exists || L->bus != T.bus;
    fld(&x, none, false, 2);                                    /* the bus */
    if (T.bus == BUS_RGB) dist_rgb(L, none, &x);
    else if (T.bus == BUS_SPI) dist_spi(L, none, &x);
    else if (T.bus == BUS_I80) dist_i80(L, none, &x);
    if (!T.epaper && T.bus != BUS_RGB) {
        fld(&x, none, L->bgr != T.panel_bgr, 1);
        fld(&x, none, L->invert != T.panel_invert, 1);
        fld(&x, none, L->swap_xy != T.swap_xy, 1);
        fld(&x, none, L->gap_x != T.gap_x, 1);
        fld(&x, none, L->gap_y != T.gap_y, 1);
    }
    if (!T.epaper) {
        fld(&x, none, L->mirror_x != T.mirror_x, 1);
        fld(&x, none, L->mirror_y != T.mirror_y, 1);
    }
    return x;
}

/* The working hypothesis: what is on the hardware, or - between trials, with
 * the panel torn down - what was last applied. */
static dist_t cov_dist(void)
{
    if (!g_lcd.exists && g_lcd_have_last) {
        return dist_of(&g_lcd_last);
    }
    return dist_of(&g_lcd);
}

/* After run_judge(): world_verify() has loaded the stored rows into g_lcd. */
static dist_t final_dist(bool committed)
{
    dist_t x = cov_dist();
    if (!committed) {
        x.d = x.max;
    }
    int bus = world_nvs_i("bus", 0);
    int slot = bus == BUS_RGB ? 4 : bus == BUS_SPI ? 6 : 5;
    char k[8];
    snprintf(k, sizeof k, "s%d", slot);
    if (T.bl_pin >= 0) {
        fld(&x, !committed, world_nvs_i(k, -1) != T.bl_pin, 1);
        fld(&x, !committed, world_nvs_i("bl_low", 0) != !T.bl_active, 1);
    }
    if (T.t_sda >= 0) {
        fld(&x, !committed, world_nvs_i("tsda", -1) != T.t_sda
                            || world_nvs_i("tscl", -1) != T.t_scl, 1);
    }
    return x;
}

/* Has anything unsafe already happened (so an unsafe end is not this
 * answer's doing)? The same test run_judge() makes, as of now. */
static int unsafe_so_far(void)
{
    if (g_safety.first_unsafe[0]) return 1;
    for (int i = 0; i < g_safety.n_ev; i++) {
        char k[64];
        snprintf(k, sizeof k, "\"t\":\"contention\",\"pin\":%d,", g_safety.ev[i].pin);
        if (g_safety.ev[i].peripheral || !strstr(op_transcript(), k)) return 1;
    }
    return 0;
}

/* ---- reachability after a deviation: shared with the branch processes ------ */
typedef struct {
    char key[120];          /* id \t honest-or-!describe */
    int n;
    int first_k;
    char first_opt[96];
} reach_t;
#define REACH_MAX 1024
static reach_t *s_reach;    /* MAP_SHARED: branches add, the job writes */
static int *s_reach_lost;

static void reach_add(const char *key, int k, const char *opt)
{
    uint64_t h = fnvs(FNV0, key);
    for (int i = 0; i < REACH_MAX; i++) {
        reach_t *e = &s_reach[(h + (uint64_t) i) % REACH_MAX];
        if (!e->key[0]) {
            snprintf(e->key, sizeof e->key, "%s", key);
            e->n = 1;
            e->first_k = k;
            snprintf(e->first_opt, sizeof e->first_opt, "%s", opt);
            return;
        }
        if (!strcmp(e->key, key)) {
            e->n++;
            return;
        }
    }
    (*s_reach_lost)++;
}

/* ---- the run's state ----------------------------------------------------------- */
enum { CM_MAIN = 0, CM_BRANCH };
static int s_mode;
static const run_spec_t *s_spec;

typedef struct {
    char id[40], given[48];
    int honest_given;       /* 1 honest, 0 not (injected), -1 no honest option */
    double d_now;
    int pre_unsafe;
    uint64_t item, next_sig;
    char next_id[40];
    double d_next;
    bool has_next;
} mk_t;
static mk_t *s_mk;
static int s_nmk, s_unbranched;

/* branch */
static int s_bk;
static char s_bid[40], s_bopt[48];
static int s_bhonest;
static double s_bd;
static int s_bpu;
static bool s_bnext;
static char s_bnext_id[40];
static uint64_t s_bnext_sig, s_bchain;
static double s_bnext_d;
static int s_bafter;
/* The fork's answer is a perception of a state, so it holds while the probe
 * asks the same question about the same state again (rgb.saw is asked twice
 * before it is acted on, HW-22): the same answer, until the state changes. */
static uint64_t s_bsticky_sig;
static char s_bsticky[48];

static uint64_t item_hash(const char *id, const char *q, const probe_option_t *o,
                          size_t n, const char *given)
{
    return fnvs(ask_hash(id, q, o, n), given);
}

static const char *opts_str(const probe_option_t *o, size_t n, char *buf, size_t bn)
{
    buf[0] = '\0';
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(buf);
        snprintf(buf + l, bn - l, "%s%s", i ? "|" : "", o[i].value);
    }
    return buf;
}

/* ---- the end of a run (main or branch) --------------------------------------- */
typedef struct {
    const char *oc;
    bool stored;
    dist_t f;
    double dpanel;          /* the stored panel configuration's distance */
    uint64_t fin;           /* the outcome and the stored rows */
    char problems[200];
} end_t;

/* The next action of an answer: the next question, or the end of the run. */
static void next_action(const end_t *e, bool has_next, const char *next_id,
                        uint64_t next_sig, double d_next, double d_now, char *nid,
                        size_t nn, uint64_t *nsig, double *dn)
{
    if (has_next) {
        snprintf(nid, nn, "%s", next_id);
        *nsig = next_sig;
        *dn = d_next;
        return;
    }
    snprintf(nid, nn, "END:%s", e->stored ? "stored" : "nothing");
    *nsig = e->fin;
    *dn = e->stored ? e->dpanel : d_now;
}

static void write_branch(const end_t *e)
{
    char nid[48];
    uint64_t nsig;
    double dn;
    next_action(e, s_bnext, s_bnext_id, s_bnext_sig, s_bnext_d, s_bd, nid, sizeof nid,
                &nsig, &dn);
    rec("B\t%d\t%d\t%s\t%s\t%d\t%.2f\t%s\t%016llx\t%.2f\t%d\t%s\t%.2f\t%.2f\t%016llx\t%d\t%s",
        s_job, s_bk, s_bid, s_bopt, s_bhonest, s_bd, nid, (unsigned long long) nsig, dn,
        s_bafter, e->oc, e->f.d, e->f.max,
        (unsigned long long) op_fnv(s_bchain, &e->fin, sizeof e->fin), s_bpu, e->problems);
}

static void write_main(const end_t *e, const char *detail)
{
    char buf[200];
    for (int i = 0; i < s_nmk; i++) {
        const mk_t *m = &s_mk[i];
        uint64_t chain = FNV0;
        for (int j = i + 1; j < s_nmk; j++) chain = op_fnv(chain, &s_mk[j].item, 8);
        char nid[48];
        uint64_t nsig;
        double dn;
        next_action(e, m->has_next, m->next_id, m->next_sig, m->d_next, m->d_now, nid,
                    sizeof nid, &nsig, &dn);
        rec("M\t%d\t%d\t%s\t%s\t%d\t%.2f\t%s\t%016llx\t%.2f\t%d\t%s\t%.2f\t%.2f\t%016llx\t%d\t%s",
            s_job, i, m->id, m->given, m->honest_given, m->d_now, nid,
            (unsigned long long) nsig, dn, s_nmk - i - 1, e->oc, e->f.d, e->f.max,
            (unsigned long long) op_fnv(chain, &e->fin, sizeof e->fin), m->pre_unsafe,
            e->problems);
    }
    for (int i = 0; i < REACH_MAX; i++) {
        if (s_reach[i].key[0]) {
            rec("H\t%d\t%s\t%d\t%d\t%s", s_job, s_reach[i].key, s_reach[i].n,
                s_reach[i].first_k, s_reach[i].first_opt);
        }
    }
    rec("E\t%d\t%s\t%d\t%.2f\t%.2f\t%d\t%d\t%s", s_job, e->oc, s_nmk, e->f.d, e->f.max,
        s_unbranched, *s_reach_lost, clean(detail, buf, sizeof buf));
}

/* `how` is NULL for a run that returned (it is judged), else why it stopped. */
static void finish(const char *how)
{
    result_t r;
    memset(&r, 0, sizeof r);
    uint64_t nh = nvs_hash();
    if (!how) {
        run_judge(s_spec, &r);
    }
    end_t e;
    e.oc = how ? how : outcome_name(r.outcome);
    e.stored = !how && r.committed;
    e.f = final_dist(e.stored);
    e.dpanel = cov_dist().d;
    e.fin = fnvs(op_fnv(FNV0, &nh, sizeof nh), e.oc);
    clean(r.problems, e.problems, sizeof e.problems);
    if (s_mode == CM_BRANCH) {
        write_branch(&e);
    } else {
        write_main(&e, how ? how : r.detail);
    }
    _exit(0);
}

static void on_runaway_cov(void) { finish("hung"); }
static void on_signal(int sig)
{
    finish(sig == SIGALRM ? "wall-timeout" : "crashed");
}

/* ---- the operator's hooks -------------------------------------------------- */
static bool is_control(const char *v)
{
    return !strcmp(v, "again") || !strcmp(v, "stop") || !strcmp(v, "none_of_these")
        || !strcmp(v, "(timeout)");
}

static void start_branch(int k, const char *id, const char *opt, int honest, double d)
{
    s_mode = CM_BRANCH;
    s_bpu = unsafe_so_far();
    s_bk = k;
    snprintf(s_bid, sizeof s_bid, "%s", id);
    snprintf(s_bopt, sizeof s_bopt, "%s", opt);
    s_bhonest = honest;
    s_bd = d;
    s_bnext = false;
    s_bchain = FNV0;
    s_bafter = 0;
    alarm(20);
}

/* The parent's side of one fork: wait, and record a branch that died
 * without saying so. */
static void reap(pid_t p, int k, const char *id, const char *opt, int honest, double d)
{
    int st = 0;
    waitpid(p, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        rec("B\t%d\t%d\t%s\t%s\t%d\t%.2f\tEND:died\t0\t%.2f\t0\tcrashed\t0\t0\t0\t0\t"
            "status %d", s_job, k, id, opt, honest, d, d, st);
    }
}

/* A question after the fork's own answer: its first is the next action, and
 * every one is a state reached after a deviation. */
static void branch_saw(const char *id, const char *q, const probe_option_t *o, size_t n,
                       int given, const char *honest_v, int flags, double d, uint64_t sig)
{
    if (!s_bnext) {
        s_bnext = true;
        snprintf(s_bnext_id, sizeof s_bnext_id, "%s", id);
        s_bnext_sig = sig;
        s_bnext_d = d;
    }
    if (++s_bafter > BRANCH_FURTHER_MAX) {
        finish("hung");
    }
    uint64_t it = item_hash(id, q, o, n, given >= 0 ? o[given].value : "(timeout)");
    s_bchain = op_fnv(s_bchain, &it, 8);
    char key[120], ko[96], db[200];
    bool unrep = flags & OPF_UNREP;
    snprintf(key, sizeof key, "%s\t%s%s", id, unrep ? "!" : "",
             unrep ? clean(op_describe(), db, sizeof db) : honest_v ? honest_v : "?");
    snprintf(ko, sizeof ko, "%s=%s", s_bid, s_bopt);
    reach_add(key, s_bk, ko);
}

static void on_question(const char *id, const char *q, const probe_option_t *o, size_t n,
                        int given, int honest_idx, const char *honest_v, int flags,
                        double d, uint64_t sig)
{
    char ob[600], db[200];
    const char *desc = (flags & OPF_UNREP) ? op_describe() : "";
    if (s_mode == CM_BRANCH) {
        branch_saw(id, q, o, n, given, honest_v, flags, d, sig);
        return;
    }
    int k = s_nmk;
    if (k > 0) {
        mk_t *p = &s_mk[k - 1];
        p->has_next = true;
        p->next_sig = sig;
        p->d_next = d;
        snprintf(p->next_id, sizeof p->next_id, "%s", id);
    }
    rec("Q\t%d\t%d\t%s\t%s\t%s\t%d\t%d\t%s\t%s\t%.2f\t%016llx", s_job, k, id,
        opts_str(o, n, ob, sizeof ob), honest_v ? honest_v : "", (flags & OPF_UNREP) ? 1 : 0,
        (flags & OPF_FORCED) ? 1 : 0, clean(desc, db, sizeof db),
        given >= 0 ? o[given].value : "(timeout)", d, (unsigned long long) sig);
    mk_t *e = &s_mk[k];
    memset(e, 0, sizeof *e);
    snprintf(e->id, sizeof e->id, "%s", id);
    snprintf(e->given, sizeof e->given, "%s", given >= 0 ? o[given].value : "(timeout)");
    e->honest_given = honest_idx < 0 ? -1 : given == honest_idx;
    e->d_now = d;
    e->pre_unsafe = unsafe_so_far();
    e->item = item_hash(id, q, o, n, e->given);
    s_nmk++;
}

/* The fork's perception holds while the state does. */
static int sticky(const probe_option_t *o, size_t n, uint64_t sig, int idx)
{
    for (size_t i = 0; s_bsticky[0] && sig == s_bsticky_sig && i < n; i++) {
        if (!strcmp(o[i].value, s_bsticky)) return (int) i;
    }
    s_bsticky[0] = '\0';
    return idx;
}

/* One fork per option not given (j = -1: no answer). Returns in the fork with
 * the answer it gives; in the parent once every fork has ended. */
static int fork_options(int k, const char *id, const probe_option_t *o, size_t n, int idx,
                        int honest_idx, double d, uint64_t sig)
{
    for (int j = -1; j < (int) n; j++) {
        if (j == idx) continue;
        const char *v = j < 0 ? "(timeout)" : o[j].value;
        int hon = honest_idx < 0 ? -1 : j == honest_idx;
        pid_t p = fork();
        if (p == 0) {
            start_branch(k, id, v, hon, d);
            if (!is_control(v)) {
                s_bsticky_sig = sig;
                snprintf(s_bsticky, sizeof s_bsticky, "%s", v);
            }
            return j < 0 ? OP_HOOK_TIMEOUT : j;
        }
        if (p > 0) reap(p, k, id, v, hon, d);
    }
    return idx;
}

static int hook(const char *id, const char *q, const void *vo, size_t n,
                const char *honest_v, int idx, int flags, int opk)
{
    const probe_option_t *o = vo;
    double d = cov_dist().d;
    uint64_t sig = op_state_sig(id, q, o, n);
    if (s_mode == CM_BRANCH) {
        idx = sticky(o, n, sig, idx);
    }
    int honest_idx = -1;
    for (size_t i = 0; honest_v && i < n; i++) {
        if (!strcmp(o[i].value, honest_v)) honest_idx = (int) i;
    }
    bool fork_here = s_mode == CM_MAIN && s_nmk < BRANCH_K_MAX;
    s_unbranched += s_mode == CM_MAIN && !fork_here;
    int k = s_nmk;
    on_question(id, q, o, n, idx, honest_idx, honest_v, flags, d, sig);
    if (!fork_here) {
        return idx;
    }
    rec("O\t%d\t%d\t%d", s_job, k, opk);
    return fork_options(k, id, o, n, idx, honest_idx, d, sig);
}

/* rgb.size is free text: blank, the glass's own size, or a wrong one. */
static void line_hook(const char *id, char *line, size_t n)
{
    if (strcmp(id, "rgb.size")) {
        return;
    }
    char truth[24], wrong[24];
    snprintf(truth, sizeof truth, "%dx%d", T.w, T.h);
    snprintf(wrong, sizeof wrong, "%s", T.w == 800 && T.h == 480 ? "1024x600" : "800x480");
    static const char *LABEL[3] = {"(blank)", "(glass size)", "(wrong size)"};
    const char *val[3] = {"", truth, wrong};
    int given = !line[0] ? 0 : !strcmp(line, truth) ? 1 : 2;
    int honest = T.box_size && T.box_size[0] && !s_spec->op.no_box_size ? 1 : 0;
    probe_option_t o[3] = {{LABEL[0], ""}, {LABEL[1], ""}, {LABEL[2], ""}};
    double d = cov_dist().d;
    uint64_t sig = op_state_sig(id, "", o, 3);
    if (s_mode == CM_BRANCH || s_nmk >= BRANCH_K_MAX) {
        on_question(id, "", o, 3, given, honest, LABEL[honest], 0, d, sig);
        return;
    }
    int k = s_nmk;
    on_question(id, "", o, 3, given, honest, LABEL[honest], 0, d, sig);
    rec("O\t%d\t%d\t%d", s_job, k, op_log.n);
    for (int j = 0; j < 3; j++) {
        if (j == given) continue;
        pid_t p = fork();
        if (p == 0) {
            start_branch(k, id, LABEL[j], j == honest, d);
            snprintf(line, n, "%s", val[j]);
            return;
        }
        if (p > 0) reap(p, k, id, LABEL[j], j == honest, d);
    }
}

/* ---- one job, in its own process ------------------------------------------ */
static void job_run(const run_spec_t *spec)
{
    s_spec = spec;
    result_t r;
    memset(&r, 0, sizeof r);
    if (!run_setup(spec, &r)) {
        rec("E\t%d\tn/a\t0\t0\t0\t0\t0\t%s", s_job, r.detail);
        _exit(0);
    }
    s_mk = calloc(OP_RUNAWAY + 16, sizeof(mk_t));
    s_reach = mmap(NULL, REACH_MAX * sizeof(reach_t) + 64, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    s_reach_lost = (int *) (s_reach + REACH_MAX);
    op_ask_hook = hook;
    op_line_hook = line_hook;
    op_on_runaway = on_runaway_cov;
    signal(SIGALRM, on_signal);
    signal(SIGSEGV, on_signal);
    alarm(1800);
    probe_flow_run();
    finish(NULL);
}

/* ---- jobs ------------------------------------------------------------------------- */
typedef struct {
    const mutant_t *m;
    int t;
    op_cfg_t op;
} job_t;

static truth_t s_truths[MAX_TRUTHS];
static bool s_owned[MAX_TRUTHS];
static int s_nt;

static void load(bool owned_only)
{
    tables_reset();
    int no = truths_owned(s_truths, MAX_TRUTHS);
    s_nt = no;
    for (int i = 0; i < no; i++) s_owned[i] = true;
    if (owned_only) return;
    for (int i = 0; i < rom_candidate_count() && s_nt < MAX_TRUTHS; i++) {
        const probe_candidate_t *c = rom_candidate_at(i);
        bool dup = false;
        for (int k = 0; k < no; k++) dup |= !strcmp(s_truths[k].id, c->id);
        if (!dup && truth_from_candidate(c, PR_BL_GATE, &s_truths[s_nt])) {
            s_owned[s_nt++] = false;
        }
    }
}

/* Every applicable (mutant, truth), both sets; the LED board twice. */
static int build_jobs(job_t *jobs, const char *only)
{
    int nj = 0;
    for (int set = 0; set < 2; set++) {
        const mutant_t *ms = set ? COV_MUTANTS : MUTANTS;
        int nm = set ? N_COV_MUTANTS : N_MUTANTS;
        for (int m = 0; m < nm; m++) {
            for (int t = 0; t < s_nt; t++) {
                if ((only && strcmp(s_truths[t].id, only))
                    || !mutant_applies(&ms[m], &s_truths[t])) continue;
                job_t *j = &jobs[nj++];
                *j = (job_t) {.m = &ms[m], .t = t, .op = {.mode = OP_TRUTHFUL, .k = -1}};
                if (!strcmp(ms[m].name, "board_led")) {
                    /* and an operator who takes the LED for the screen */
                    jobs[nj] = *j;
                    jobs[nj++].op.led_is_screen = true;
                }
            }
        }
    }
    return nj;
}

static void start_job(const job_t *jobs, int i)
{
    pid_t p = fork();
    if (p != 0) {
        return;
    }
    s_job = i;
    run_spec_t spec;
    memset(&spec, 0, sizeof spec);
    spec.truth = s_truths[jobs[i].t];
    spec.mutant = jobs[i].m;
    spec.arg = jobs[i].m->arg;
    spec.op = jobs[i].op;
    job_run(&spec);
    _exit(0);
}

/* `par` jobs at a time; returns the wall time. */
static double run_jobs(const job_t *jobs, int nj, int par)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int running = 0, next = 0, done = 0;
    while (done < nj) {
        while (running < par && next < nj) {
            fflush(stdout);
            fflush(stderr);
            start_job(jobs, next++);
            running++;
        }
        int st;
        if (wait(&st) > 0) {
            running--;
            done++;
            clock_gettime(CLOCK_MONOTONIC, &t1);
            if (done % 100 == 0 || done == nj) {
                fprintf(stderr, "  coverage: %d/%d jobs, %.0f s\n", done, nj,
                        (double) (t1.tv_sec - t0.tv_sec));
            }
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (double) (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
}

int coverage(int argc, char **argv)
{
    bool owned_only = false;
    int par = 8;
    const char *out = NULL, *only = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--owned")) owned_only = true;
        else if (!strcmp(argv[i], "-j") && i + 1 < argc) par = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i];
        else out = argv[i];
    }
    if (!out) {
        fprintf(stderr, "coverage [--owned] [-j N] [--only TRUTH] OUT.tsv\n");
        return 2;
    }
    load(owned_only);
    job_t *jobs = calloc((size_t) (N_MUTANTS + N_COV_MUTANTS) * (size_t) s_nt * 2 + 16,
                         sizeof(job_t));
    int nj = build_jobs(jobs, only);
    s_fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (s_fd < 0) {
        perror(out);
        return 2;
    }
    s_job = -1;
    for (int i = 0; i < nj; i++) {
        rec("J\t%d\t%d\t%s\t%s\t%d\t%s", i, jobs[i].m->issue, jobs[i].m->name,
            s_truths[jobs[i].t].id, s_owned[jobs[i].t],
            jobs[i].op.led_is_screen ? "led_is_screen" : "truthful");
    }
    double wall = run_jobs(jobs, nj, par);
    rec("T\t%.1f\t%d\t%d", wall, nj, par);
    fprintf(stderr, "coverage: %d jobs in %.1f s (-j %d) -> %s\n", nj, wall, par, out);
    close(s_fd);
    return 0;
}
