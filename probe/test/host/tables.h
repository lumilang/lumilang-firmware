/* tables.c: the writable board tables and the generated originals. */
#pragma once

#include "board_profiles.h"

extern probe_board_t       sim_boards[];
extern probe_candidate_t   sim_candidates[];

void tables_reset(void);
const probe_candidate_t *rom_candidate(const char *id);
int rom_candidate_count(void);
const probe_candidate_t *rom_candidate_at(int i);
probe_candidate_t *sim_candidate(const char *id);
probe_board_t *sim_board(const char *id);
int rom_role_pins(const char *role, int *out, int max);
