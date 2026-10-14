/* truths.c: the boards the backtest runs against. */
#pragma once

#include "board_profiles.h"
#include "sim.h"

bool truth_from_candidate(const probe_candidate_t *c, pin_role_t bl_role,
                          truth_t *t);
int truths_owned(truth_t *out, int max);
bool truth_rail_board(const char *id, truth_t *truth);
bool truth_i2c_case(const char *id, truth_t *truth);
bool truth_expander_case(const char *id, truth_t *truth);   /* @req HW-84 @req HW-85 */
const char *truths_skipped_owned(void);
