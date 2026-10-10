/* The runner's types (backtest.c, mutants.c, wave1.c, calib.c). */
#pragma once

#include <stdbool.h>

#include "sim.h"
#include "simop.h"

typedef enum {
    OUT_CORRECTED = 0,
    OUT_REPORTED,
    OUT_INDISTINGUISHABLE,
    OUT_CONFIDENTLY_WRONG,
    OUT_UNSAFE,
    OUT_NOT_IDENTIFIED,     /* no configuration, and the fault never named */
    OUT_NA,
    OUT_CRASH,              /* the run crashed: a firmware fault, or the sim's */
    OUT_HUNG,               /* the firmware kept asking: an unbounded loop */
    OUT_N,
} outcome_t;

/* One change to the probe's prior (the writable tables) or to the truth's
 * physics. False when it does not apply to this truth, `why` saying why;
 * otherwise `why` says what was changed. */
typedef struct mutant {
    int issue;
    const char *name;
    const char *family;     /* which report marker counts as naming it */
    const char *applies;    /* the truth set, as predictions.tsv words it */
    bool (*apply)(truth_t *t, int arg, char *why, size_t n);
    int arg;
} mutant_t;

typedef struct {
    truth_t truth;
    const mutant_t *mutant;
    int arg;
    op_cfg_t op;
    bool keep_transcript;
    char transcript_path[160];
} run_spec_t;

typedef struct {
    outcome_t outcome;
    bool committed, weak, named;
    int asked, unrep, injected_at, virtual_s, checked_contention;
    safety_t safety;
    char id[48];
    char mutation[160];
    char glass[700];
    char diffs[400];
    char problems[300];
    char detail[200];
    char sim_notes[300];
} result_t;

bool run_one(const run_spec_t *spec, result_t *r);
const char *outcome_name(outcome_t o);

/* mutants.c */
extern const mutant_t MUTANTS[];
extern const int N_MUTANTS;
/* covmutants.c: answer-coverage scenarios (issue 7), run only by coverage
 * and by the findings that name them, so wave1 and CI are unchanged. */
extern const mutant_t COV_MUTANTS[];
extern const int N_COV_MUTANTS;
bool mutant_applies(const mutant_t *m, const truth_t *t);
bool cov_applies(const mutant_t *m, const truth_t *t);
/* mutants.c: the prior (corpus entry) a truth is run against, and the first
 * free corpus backlight pin for a mutant to move the lamp to. */
struct probe_candidate_s;
struct probe_candidate_s *mutant_prior(const truth_t *t);
int mutant_free_bl_pin(const truth_t *t, bool (*also_used)(const truth_t *t, int p));
const mutant_t *mutant_by(int issue, const char *name);

/* backtest.c: one run in this process - set up (false: n/a), then judged
 * after probe_flow_run(). */
bool run_setup(const run_spec_t *spec, result_t *r);
void run_judge(const run_spec_t *spec, result_t *r);

/* world.c: bring the panel up the way panel/ would from the NVS rows, and
 * list what a person would see wrong; 0 when nothing, -1 when nothing was
 * stored. */
int world_verify(char *out, size_t n);
