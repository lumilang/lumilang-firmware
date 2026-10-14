/* backtest's modes: selftest, one, wave1 (the suite and its report). */
#include <stdio.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "backtest.h"
#include "board_profiles.h"
#include "probe.h"
#include "rolemodel.h"
#include "tables.h"
#include "truths.h"

/* ---- truths by name --------------------------------------------------------- */
static truth_t s_owned[16];
static int s_n_owned;

static void load_owned(void)
{
    if (!s_n_owned) {
        tables_reset();
        s_n_owned = truths_owned(s_owned, 16);
    }
}

bool truth_by_id(const char *id, truth_t *out)
{
    load_owned();
    for (int i = 0; i < s_n_owned; i++) {
        if (!strcmp(s_owned[i].id, id)) {
            *out = s_owned[i];
            return true;
        }
    }
    if (truth_rail_board(id, out) || truth_i2c_case(id, out) || truth_expander_case(id, out)) {
        return true;
    }
    const probe_candidate_t *c = rom_candidate(id);
    return c && truth_from_candidate(c, PR_BL_GATE, out);
}

const mutant_t *mutant_by(int issue, const char *name)
{
    for (int i = 0; i < N_MUTANTS; i++) {
        if (MUTANTS[i].issue == issue && !strcmp(MUTANTS[i].name, name)) {
            return &MUTANTS[i];
        }
    }
    for (int i = 0; i < N_COV_MUTANTS; i++) {
        if (COV_MUTANTS[i].issue == issue && !strcmp(COV_MUTANTS[i].name, name)) {
            return &COV_MUTANTS[i];
        }
    }
    return NULL;
}

/* truthful | wrong | again | timeout | stale | pick:VALUE (an operator script:
 * question k answered VALUE, "(timeout)" for no answer). */
static op_mode_t mode_of(const char *s, op_cfg_t *op)
{
    if (!strncmp(s, "pick:", 5)) {
        snprintf(op->pick, sizeof op->pick, "%s", s + 5);
        return OP_PICK;
    }
    if (!strcmp(s, "wrong")) return OP_WRONG;
    if (!strcmp(s, "again")) return OP_AGAIN;
    if (!strcmp(s, "timeout")) return OP_TIMEOUT;
    if (!strcmp(s, "stale")) return OP_STALE;
    return OP_TRUTHFUL;
}

/* one ISSUE TRUTH MUTANT [MODE K] [led] [nobox] - transcript and verdict. */
int one(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "one ISSUE TRUTH MUTANT [MODE K]\n");
        return 2;
    }
    run_spec_t spec;
    memset(&spec, 0, sizeof spec);
    if (!truth_by_id(argv[1], &spec.truth)) {
        fprintf(stderr, "no truth %s\n", argv[1]);
        return 2;
    }
    spec.mutant = mutant_by(atoi(argv[0]), argv[2]);
    if (!spec.mutant) {
        fprintf(stderr, "no mutant %s in issue %s\n", argv[2], argv[0]);
        return 2;
    }
    spec.arg = spec.mutant->arg;
    spec.op.k = -1;
    if (argc >= 5) {
        spec.op.mode = mode_of(argv[3], &spec.op);
        spec.op.k = atoi(argv[4]);
    }
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "led")) spec.op.led_is_screen = true;
        if (!strcmp(argv[i], "nobox")) spec.op.no_box_size = true;
    }
    spec.keep_transcript = true;
    snprintf(spec.transcript_path, sizeof spec.transcript_path, "/tmp/backtest-one.jsonl");
    result_t r;
    run_one(&spec, &r);
    FILE *f = fopen(spec.transcript_path, "r");
    if (f) {
        char line[2048];
        while (fgets(line, sizeof line, f)) {
            fputs(line, stdout);
        }
        fclose(f);
    }
    printf("\n== %s / %s: %s\n", spec.truth.id, spec.mutant->name, outcome_name(r.outcome));
    printf("   mutation: %s\n   questions: %d (unrepresentable %d), %d s virtual\n",
           r.mutation, r.asked, r.unrep, r.virtual_s);
    printf("   glass: %s\n   nvs diffs: %s\n   problems: %s\n   detail: %s\n"
           "   sim: %s\n   safety: contention %d, pre-consent lcd %d rgb %d, "
           "pre-discover.go drives %d\n",
           r.glass, r.diffs, r.problems, r.detail, r.sim_notes,
           r.safety.contention, r.safety.pre_consent_lcd, r.safety.pre_consent_rgb,
           r.safety.pre_discover_go_drives);
    return 0;
}

/* The pads, through pins.c's real classifier, against the role model. */
int selftest(void)
{
    static const struct { pin_role_t pr; role_t r; } MAP[] = {
        {PR_BUS, ROLE_BUS}, {PR_CS, ROLE_CS}, {PR_RESET, ROLE_RESET},
        {PR_BL_GATE, ROLE_BACKLIGHT}, {PR_BL_PINNED, ROLE_BACKLIGHT_PINNED},
        {PR_DIVIDER, ROLE_DIVIDER}, {PR_RAIL, ROLE_RAIL}, {PR_FREE, ROLE_UNCONNECTED},
    };
    int fails = 0;
    truth_t t;
    truth_by_id("dlc35010r", &t);
    printf("selftest: rolemodel.h through pins.c's probe_pin_observe_ex\n");
    for (size_t i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++) {
        for (int adc = 1; adc >= 0; adc--) {
            int gpio = adc ? 4 : 40;          /* S3: 4 has an ADC, 40 has none */
            truth_t u = t;
            u.n_extra = 0;
            u.extra[u.n_extra].gpio = gpio;
            u.extra[u.n_extra++].role = MAP[i].pr;
            u.bl_pin = -1;
            for (int k = 0; k < 16; k++) if (u.data[k] == gpio) u.data[k] = -1;
            for (int k = 0; k < 8; k++) if (u.sig[k] == gpio) u.sig[k] = -1;
            world_reset(&u);
            int mv = -1;
            probe_pin_reading_t raw;
            const char *st = probe_pin_observe_ex(gpio, &mv, &raw);
            const char *want; int wmv, wup;
            model_reads(MAP[i].r, &want, &wmv, &wup);
            pl_bl_tier_t tg = pl_backlight_tier(st, mv, raw.mv_up);
            pl_bl_tier_t tw = pl_backlight_tier(want, wmv, wup);
            /* The role model's -1 is "no ADC on that pin": its readings
             * were taken on one, so they compare where the pad has none. Its
             * millivolts compare where the pad has an ADC. */
            bool ok;
            if (wmv < 0 && wup < 0) {
                ok = adc ? !strcmp(st, want) : (!strcmp(st, want) && tg == tw);
            } else {
                ok = adc ? (!strcmp(st, want) && tg == tw) : true;
            }
            printf("  %-24s %s GPIO %2d: pins.c says %-9s %4d/%4d (%s); model %s %d/%d (%s)%s\n",
                   pl_backlight_tier_name(tw), adc ? "adc" : "   ", gpio, st, mv,
                   raw.mv_up, pl_backlight_tier_name(tg), want, wmv, wup,
                   pl_backlight_tier_name(tw), ok ? "" : "  MISMATCH");
            fails += !ok;
        }
    }
    printf("%s\n", fails ? "SELFTEST FAILED" : "selftest ok");
    return fails ? 1 : 0;
}

/* Every `|`-separated needle is in `text`; each one missing is printed. */
static bool needles_in(const char *text, const char *id, const char *needles)
{
    bool everything = true;
    for (const char *at = needles; *at; at += strcspn(at, "|"), at += (*at == '|')) {
        char needle[256];
        snprintf(needle, sizeof needle, "%.*s", (int) strcspn(at, "|"), at);
        if (!strstr(text, needle)) {
            printf("  %-4s transcript lacks %s\n", id, needle);
            everything = false;
        }
    }
    return everything;
}

/* A findings row's needles against the transcript its run kept. */
static bool needles_found(const run_spec_t *planned, const char *id, const char *needles)
{
    if (!planned->keep_transcript) {
        return true;
    }
    static char text[512 * 1024];
    FILE *file = fopen(planned->transcript_path, "r");
    size_t length = file ? fread(text, 1, sizeof text - 1, file) : 0;
    if (file) fclose(file);
    remove(planned->transcript_path);
    text[length] = '\0';
    return needles_in(text, id, needles);
}

static jmp_buf *s_reset_target;

void simulated_board_reset(void)
{
    if (s_reset_target) {
        longjmp(*s_reset_target, 1);
    }
}

/* One console command; a board reset under it ends it there and runs what the probe runs at boot. @req HW-84 */
static void dispatch_until_reset(const char *command)
{
    jmp_buf target;
    s_reset_target = &target;
    if (setjmp(target)) {
        s_reset_target = NULL;
        i2cbus_reset();
        probe_emitf("{\"t\":\"sim\",\"msg\":\"the board reset\"}");
        probe_expander_boot();
        return;
    }
    probe_console_dispatch(command, NULL);
    s_reset_target = NULL;
}

/* console TRUTH NEEDLES CMD... - console commands against a truth, in this
 * process; every `|`-separated needle must be in the transcript. @req HW-79 */
int console_mode(int argc, char **argv)
{
    run_spec_t planned;
    result_t outcome;
    memset(&planned, 0, sizeof planned);
    planned.op.k = -1;
    if (argc < 3 || !truth_by_id(argv[0], &planned.truth) || !run_setup(&planned, &outcome)) {
        fprintf(stderr, "console TRUTH NEEDLES CMD...\n");
        return 2;
    }
    for (int command = 2; command < argc; command++) {
        dispatch_until_reset(argv[command]);
    }
    bool ok = needles_in(op_transcript(), argv[0], argv[1]);
    if (!ok) {
        fputs(op_transcript(), stdout);
    }
    printf("console %s: %s\n", argv[0], ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}

/* One findings row (id, issue, truth, mutant, mode, k, outcome[, needles]) as a run; false, said, when it names
 * a truth or mutant there is none of. */
static bool row_run(char **fields, int field_count, run_spec_t *planned)
{
    memset(planned, 0, sizeof *planned);
    planned->mutant = mutant_by(atoi(fields[1]), fields[3]);
    if (!truth_by_id(fields[2], &planned->truth) || !planned->mutant) {
        printf("  %s: no truth %s or no mutant %s\n", fields[0], fields[2], fields[3]);
        return false;
    }
    planned->arg = planned->mutant->arg;
    planned->op.mode = mode_of(fields[4], &planned->op);
    planned->op.k = planned->op.mode == OP_TRUTHFUL ? -1 : atoi(fields[5]);
    planned->keep_transcript = field_count >= 8 && fields[7][0];
    snprintf(planned->transcript_path, sizeof planned->transcript_path, "/tmp/backtest-check-%d.jsonl", (int) getpid());
    return true;
}

/* check FINDINGS.tsv: every finding's reproducer still shows it. A finding a
 * fix removes fails here on purpose - move it to the fixed list then. */
int check(int argc, char **argv)
{
    if (argc < 1) {
        fprintf(stderr, "check FINDINGS.tsv\n");
        return 2;
    }
    FILE *f = fopen(argv[0], "r");
    if (!f) {
        perror(argv[0]);
        return 2;
    }
    char line[512];
    int n = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        line[strcspn(line, "\n")] = '\0';
        char *fl[8] = {0};
        int nf = 0;
        for (char *p = line; p && nf < 8; nf++) {
            fl[nf] = p;
            p = strchr(p, '\t');
            if (p) *p++ = '\0';
        }
        if (nf < 7) continue;
        run_spec_t spec;
        if (!row_run(fl, nf, &spec)) {
            bad++;
            continue;
        }
        result_t r;
        run_one(&spec, &r);
        bool ok = !strcmp(outcome_name(r.outcome), fl[6]) && needles_found(&spec, fl[0], nf >= 8 ? fl[7] : "");
        printf("  %-4s %-28s %s/%s %s@%s: %s%s\n", fl[0], fl[2], fl[1], fl[3], fl[4], fl[5],
               outcome_name(r.outcome), ok ? "" : "   <- the finding no longer reproduces");
        n++;
        bad += !ok;
    }
    fclose(f);
    printf("findings: %d reproducer(s), %d changed\n", n, bad);
    return bad ? 1 : 0;
}
