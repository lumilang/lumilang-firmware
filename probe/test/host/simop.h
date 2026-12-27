/* The operator's knobs and its record of a run (simop.c). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    OP_TRUTHFUL = 0,
    OP_WRONG,       /* one plausible misreading at question k */
    OP_AGAIN,       /* "again" once, at the first question from k that has it */
    OP_TIMEOUT,     /* no answer at question k */
    OP_STALE,       /* answers question k about the previous look */
    OP_PICK,        /* answers question k with the option `pick` names, honest or not
                     * (an operator script: answer-coverage scenarios) */
} op_mode_t;

typedef struct {
    op_mode_t mode;
    int k;
    bool led_is_screen;   /* counts the board LED blinking as the screen */
    bool no_box_size;     /* nothing on the box: rgb.size left blank */
    char pick[24];        /* OP_PICK: the option value; "(timeout)" for no answer */
} op_cfg_t;

enum { OPF_UNREP = 1, OPF_FORCED = 2, OPF_INJECTED = 4, OPF_TEXT = 8 };

#define OP_LOG_MAX 160
typedef struct {
    char id[40], honest[48], given[48];
    int flags, kind;
    bool lit;
} op_q_t;

typedef struct {
    op_q_t q[OP_LOG_MAX];
    int n, unrep, injected_at;
    bool tx_truncated;
    char last_id[40];
} op_log_t;

extern op_cfg_t op_cfg;
extern op_log_t op_log;
#define OP_RUNAWAY 400
extern void (*op_on_runaway)(void);

void op_reset(void);
const char *op_transcript(void);
const char *op_hue_name(unsigned rgb);
#include <stddef.h>
#include "sim.h"
const char *op_answer(const char *id, const char *q, const scene_t *s,
                      const void *opts, size_t n);
void op_answered(const char *id, const char *value);
void op_set_prev_lit(bool lit);

/* coverage.c: called at every choice question once the operator has picked
 * (honest, or injected), before the answer is acted on. Returns the option
 * index to give instead, or OP_HOOK_TIMEOUT for no answer at all. NULL in
 * every other mode. `honest` is NULL when no rule gave one; op_describe()
 * says what the operator would have typed. */
#define OP_HOOK_TIMEOUT (-2)
extern int (*op_ask_hook)(const char *id, const char *q, const void *opts, size_t n,
                          const char *honest, int idx, int flags, int k);
/* coverage.c: called at every free-text question; may replace the line. */
extern void (*op_line_hook)(const char *id, char *line, size_t n);
const char *op_describe(void);
/* The question and what is on the hardware as it is asked: two asks with the
 * same signature are the same look. */
uint64_t op_state_sig(const char *id, const char *q, const void *opts, size_t n);
uint64_t op_fnv(uint64_t h, const void *p, size_t n);    /* FNV-1a, for coverage.c too */
