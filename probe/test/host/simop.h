/* The operator's knobs and its record of a run (simop.c). */
#pragma once

#include <stdbool.h>

typedef enum {
    OP_TRUTHFUL = 0,
    OP_WRONG,       /* one plausible misreading at question k */
    OP_AGAIN,       /* "again" once, at the first question from k that has it */
    OP_TIMEOUT,     /* no answer at question k */
    OP_STALE,       /* answers question k about the previous look */
} op_mode_t;

typedef struct {
    op_mode_t mode;
    int k;
    bool led_is_screen;   /* counts the board LED blinking as the screen */
    bool no_box_size;     /* nothing on the box: rgb.size left blank */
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
void op_set_prev_lit(bool lit);
